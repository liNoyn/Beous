// Connections from their first packet to the recording that comes out of them.

#include "mod/BeousMod.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "mc/deps/core/utility/BinaryStream.h"
#include "mc/network/NetworkIdentifier.h"
#include "mc/network/Packet.h"
#include "mc/network/packet/SubChunkPacket.h"

#include "recording/Packets.h"

namespace beous {

constexpr std::size_t kMaxPending   = 128u << 20; // bytes buffered for one connection before the name is known

constexpr auto        kPendingLimit = std::chrono::seconds(90);

void BeousMod::updateActive() {
    mArmedCount = static_cast<int>(mArmed.size());
    int live    = 0;
    for (auto& [k, c] : mConns) live += c.recording && c.area ? 1 : 0;
    mLiveAreas = live;
    mActive     = !mArmed.empty() || !mConns.empty();
}

bool BeousMod::onSend(NetworkIdentifier const& id, Packet const& packet, std::string const& data) {
    auto key = id.getHash();
    auto now = Clock::now();
    int  pid = packetId(data);
    std::shared_ptr<Recording> rec;
    bool                       withhold = false;
    bool skipOwn = mLiveAreas.load(std::memory_order_relaxed) > 0 && isAreaPacket(pid) && captureArea(key, pid, data, now);
    std::string preface; // written before this packet (a RemoveActor for an actor BDS now shows itself)
    std::string camData; // for a camera's own recording: the packet without the other cameras
    int         camHide = 0;
    if (hasCams()) {
        bool isCam;
        {
            std::lock_guard lock(mMutex);
            isCam = mCamHashes.contains(key);
        }
        if (isCam) camHide = hideCameras(key, packet, data, camData, true);
    }
    std::string const& recordData = camHide == 2 ? camData : data;
    if (mLiveAreas.load(std::memory_order_relaxed) > 0) {
        std::uint64_t rid;
        if (actorPacketRuntimeId(pid, data, rid)) captureActor(key, rid, data, now);
    }
    {
        std::lock_guard lock(mMutex);
        auto it = mConns.find(key);
        if (it == mConns.end()) {
            if (mArmed.empty()) return false;
            // Only a connection seen from its first packet can become a recording.
            if (pid != kNetworkSettings && pid != kServerToClientHandshake) return false;
            auto& c          = mConns[key];
            c.pending        = std::make_unique<Pending>();
            c.fill.ignoreClientAnswers = mFillTest;
            c.pending->first = now;
            updateActive();
            it = mConns.find(key);
        }
        auto& c = it->second;
        if ((pid == 12 || pid == 13 || pid == 15) && !c.group) { // BDS adds an actor: if we added it ourselves, take ours out first
            std::uint64_t rid;
            if (addedRuntimeId(pid, data, rid)) {
                if (auto o = c.ours.find(rid); o != c.ours.end()) {
                    preface = removeActorBytes(o->second.uid);
                    c.ours.erase(o);
                }
                c.bdsShown.insert(rid);
            }
        } else if (pid == 14) {
            std::int64_t uid;
            if (removeActorUniqueId(data, uid))
                if (auto r = mUniqueToRuntime.find(uid); r != mUniqueToRuntime.end()) c.bdsShown.erase(r->second.rid);
        }
        if (pid == kLevelChunk) c.fill.level(data, now);
        else if (pid == kSubChunk && static_cast<int>(packet.getId()) == kSubChunk)
            withhold = c.fill.response(static_cast<SubChunkPacket const&>(packet));
        if (c.pending) {
            if (now - c.pending->first > kPendingLimit || c.pending->bytes + data.size() > kMaxPending) {
                mConns.erase(it); // never identified (or far too much before the player exists)
                updateActive();
                return false;
            }
            c.pending->bytes += data.size();
            c.pending->packets.emplace_back(now, data);
            return withhold;
        }
        rec = c.recording;
        if (rec && (camHide == 1 || (c.group && !groupAccept(c, key, pid, recordData, now)))) rec.reset();
        if (rec && c.group && key == c.group->primary) noteGroupPacket(*c.group, pid, recordData, c.cameraRid, now);
        if (rec && c.area && !skipOwn && !c.group && (isAreaPacket(pid) || !c.seen.empty())) {
            auto h = std::hash<std::string_view>{}(data);
            if (auto s = c.seen.find(h); s != c.seen.end() && now - s->second < std::chrono::seconds(2)) {
                skipOwn = true;
                ++mOwnSkipped;
            } else if (isAreaPacket(pid)) {
                c.seen[h] = now; // recorded below: another player's copy of the same change is not added again
            }
        }
    }
    if (pid == 9 && !mRecordChat) rec.reset(); // Text: chat, /say, /tell, join messages
    if (rec && !preface.empty()) rec->packet(now, preface);
    if (rec && !skipOwn) rec->packet(now, recordData);
    return withhold;
}

bool BeousMod::takeInjected(void const* peer, std::string& out) {
    std::lock_guard lock(mInjectMutex);
    auto it = mInject.find(peer);
    if (it == mInject.end() || it->second.packets.empty()) return false;
    out = std::move(it->second.packets.front());
    it->second.packets.pop_front();
    --mInjectCount;
    if (it->second.packets.empty()) mInject.erase(it);
    return true;
}

void BeousMod::onReceiveRaw(std::string& data) {
    std::uint32_t header;
    std::size_t   n;
    if (!readVarUInt(data, header, n)) return;
    int pid = static_cast<int>(header & 1023);
    if (pid == kRequestNetworkSettings && data.size() >= n + 4) {
        auto b    = reinterpret_cast<std::uint8_t const*>(data.data() + n);
        mProtocol = static_cast<int>((b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3]);
    } else if (pid == kClientCacheStatus && data.size() >= n + 1 && armed()) {
        if (data[n] != 0) {
            data[n] = 0;
            ++mForcedCache;
        }
    }
}

void BeousMod::onAuthInput(NetworkIdentifier const& id, Packet const& packet) {
    std::shared_ptr<Recording> rec;
    {
        std::lock_guard lock(mMutex);
        auto            it = mConns.find(id.getHash());
        if (it == mConns.end() || !it->second.recording) return;
        // A grid has one local player: the first camera. The others' input would make it jump between tiles.
        if (it->second.group && it->second.group->primary != id.getHash()) return;
        rec = it->second.recording;
    }
    auto        now = Clock::now();
    std::string raw;
    putVarUInt(raw, static_cast<std::uint32_t>(packet.getId()) & 1023);
    BinaryStream stream(raw);
    packet.write(stream);
    rec->event(
        now,
        nlohmann::json{
            {"e",              "upstream"                                   },
            {"encoding",       "base64"                                     },
            {"recordingPoint", "before-proxy-rewrite"                       },
            {"packetId",       static_cast<int>(packet.getId()) & 1023      },
            {"data",           base64(raw)                                  }
    }
    );
}

void BeousMod::onConnect(NetworkIdentifier const& id, std::string const& name, std::uint64_t rid) {
    std::shared_ptr<Recording> started;
    {
        std::lock_guard lock(mMutex);
        auto            it = mConns.find(id.getHash());
        if (it == mConns.end() || !it->second.pending) return;
        auto armed = mArmed.find(lower(name));
        if (armed == mArmed.end()) {
            mConns.erase(it);
            updateActive();
            return;
        }
        if (auto g = mGroupOfCam.find(lower(name)); g != mGroupOfCam.end() && g->second->rec) {
            // a further camera of a grid: it feeds the recording the first camera started
            if (auto lk = g->second->lostKey.find(lower(name)); lk != g->second->lostKey.end()) {
                // back after leaving: the chunks it recorded and the actors it showed are its own again
                auto old = lk->second, now = id.getHash();
                g->second->lostKey.erase(lk);
                for (auto& [chunk, owner] : g->second->chunkOwner)
                    if (owner == old) owner = now;
                for (auto& [actor, who] : g->second->present)
                    if (who.erase(old)) who.insert(now);
            }
            it->second.pending.reset();
            it->second.recording = g->second->rec;
            it->second.group     = g->second;
            it->second.player    = name;
            it->second.cameraRid = rid;
            mArmed.erase(armed);
            mCamRids.insert(rid);
            mCamHashes.insert(id.getHash());
            ++g->second->joined;
            updateActive();
            getSelf().getLogger().info("{}: joined the recording of {}", name, g->second->name);
            return;
        }
        try {
            auto g  = mGroupOfCam.find(lower(name));
            if (g != mGroupOfCam.end() && !g->second->rec) // the game start so far, kept for parts carried over
                for (auto& [at, data] : it->second.pending->packets) {
                    std::size_t i = 0;
                    bool        ok;
                    auto        pid = static_cast<int>(readVarUInt64(data, i, ok) & 1023);
                    if (ok) noteGroupPacket(*g->second, pid, data, rid, at);
                }
            started = start(name, *it->second.pending, g != mGroupOfCam.end() ? g->second.get() : nullptr);
        } catch (std::exception const& e) {
            getSelf().getLogger().error("{}: cannot start recording: {}", name, e.what());
            if (auto g = mGroupOfCam.find(lower(name)); g != mGroupOfCam.end()) g->second->startFailed = true;
        }
        mArmed.erase(armed);
        if (started) {
            it->second.pending.reset();
            it->second.recording = started;
            it->second.player    = name;
            it->second.cameraRid = rid;
            if (auto g = mGroupOfCam.find(lower(name)); g != mGroupOfCam.end()) {
                g->second->rec     = started;
                g->second->primary = id.getHash();
                ++g->second->joined;
                it->second.group   = g->second;
                it->second.area    = g->second->area; // what happens in the area beyond the cameras' sight, from BDS
            }
            if (mGroupOfCam.contains(lower(name)) || mCamNames.contains(lower(name))) {
                mCamRids.insert(rid);
                mCamHashes.insert(id.getHash());
            }
        } else {
            mConns.erase(it);
        }
        updateActive();
    }
    if (started) getSelf().getLogger().info("{}: recording started: {}", name, utf8(started->path()));
}

std::shared_ptr<Recording> BeousMod::start(std::string const& name, Pending& pending, Group const* group) {
    std::filesystem::create_directories(mDir);
    std::string safe;
    for (char c : name) safe.push_back(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' ? c : '_');
    if (group) {
        safe.clear();
        for (char c : group->name) safe.push_back(std::isalnum(static_cast<unsigned char>(c)) || c == '_' ? c : '_');
    }
    // Never over an existing recording (started, stopped and started again within a second): the next free second.
    std::filesystem::path path;
    for (int later = 0; later == 0 || std::filesystem::exists(path); ++later)
        path = mDir / fromUtf8(safe + "-" + fileNamePart(mServer) + "-" + stamp("%Y%m%d-%H%M%S", later)
                               + (group ? "-p" + std::to_string(group->part) : "") + ".brec");
    nlohmann::ordered_json header{
        {"format",            1                                                            },
        {"mode",              "follow"                                                     },
        {"player",            name                                                         },
        {"bedrockProtocol",   mProtocol.load() ? mProtocol.load() : 2225                   },
        {"startedAt",         stamp("%Y-%m-%dT%H:%M:%SZ")                                  },
        {"midStream",         false                                                        },
        {"connectionMarkers", "identity-v1"                                                },
        {"gapOrder",          "sequence-v1"                                                },
        {"terrainCache",      mForcedCache.load() ? "disabled-for-recorded-connections" : "client-negotiated"},
        {"terrainFill",       "mod-requested-v1"                                           },
        {"recorder",          "levilamina-beous"                                       },
        {"server",            mServer                                                      },
        {"name",              group ? group->name : name                                   },
        {"title",             group ? group->title : name                                  },
        {"part",              group ? group->part : 1                                      },
        {"camera",            group ? "beous-virtual" : "player"                           },
        // For live conversion: the file is flushed as it is written, and these spare the converter a pass over it.
        {"live",              "tail-v1"                                                    },
        {"dimensionAware",    true                                                         },
        {"note",              "downstream as serialized by BDS, plus auxiliary gameplay input"}
    };
    if (group && group->archiveRadius >= 0) header["archiveRadius"] = group->archiveRadius;
    auto rec = std::make_shared<Recording>(path, header.dump(), name, pending.first);
    if (group) rec->maxBytes = group->limitBytes;
    rec->connectionId = "connection-" + std::to_string(++mConnectionSeq);
    rec->event(
        pending.first,
        nlohmann::json{
            {"e",            "server"         },
            {"name",         mServer          },
            {"connectionId", rec->connectionId}
    }
    );
    for (auto& [at, data] : pending.packets) rec->packet(at, data);
    pending.packets.clear();
    return rec;
}

void BeousMod::onDisconnect(NetworkIdentifier const& id) {
    std::shared_ptr<Recording> rec;
    std::uint64_t              filled = 0, answers = 0;
    {
        std::lock_guard lock(mMutex);
        auto            it = mConns.find(id.getHash());
        if (it == mConns.end()) return;
        mCamHashes.erase(id.getHash());
        mCamRids.erase(it->second.cameraRid);
        if (it->second.group && it->second.group->primary != id.getHash()) { // a further grid camera
            // Its cell is no longer seen: tickSessions starts it again into the same file (restartLost).
            auto& g = *it->second.group;
            g.lostKey[lower(it->second.player)] = id.getHash();
            g.rejoin.push_back(it->second.player);
            --g.joined;
            mConns.erase(it);
            updateActive();
            return;
        }
        rec     = std::move(it->second.recording);
        filled  = it->second.fill.requestedSections;
        answers = it->second.fill.withheldResponses;
        mConns.erase(it);
        updateActive();
    }
    if (!rec) return;
    rec->event(Clock::now(), nlohmann::json{{"e", "connection_end"}, {"connectionId", rec->connectionId}});
    {
        std::string text;
        {
            std::lock_guard lock(mMutex);
            for (auto& [pid, n] : mBroadcastCounts) text += std::to_string(pid) + ":" + std::to_string(n) + " ";
            text += "own-skipped:" + std::to_string(mOwnSkipped);
        }
        if (!text.empty()) getSelf().getLogger().info("Picked up from area broadcasts: {}", text);
    }
    save(rec, {}, [this, filled, answers](Recording& r, SaveResult const& result) {
        if (!result.complete()) {
            getSelf().getLogger().error("{}: left, recording {}: {}", r.player(), result.text(), utf8(r.path()));
            return;
        }
        getSelf().getLogger().info(
            "{}: left, recording saved ({} sections filled, {} replies): {}",
            r.player(),
            filled,
            answers,
            utf8(r.path())
        );
    });
}

void BeousMod::stopAll(std::string const& reason, bool wait) {
    std::vector<std::shared_ptr<Recording>> recs;
    {
        std::lock_guard lock(mMutex);
        for (auto& [k, c] : mConns) // a grid's cameras share one recording: once each
            if (c.recording && std::find(recs.begin(), recs.end(), c.recording) == recs.end()) recs.push_back(c.recording);
        mConns.clear();
        mArmed.clear();
        updateActive();
    }
    for (auto& rec : recs)
        save(rec, reason, [this](Recording& r, SaveResult const& result) {
            if (result.complete()) getSelf().getLogger().info("{}: recording saved: {}", r.player(), utf8(r.path()));
            else getSelf().getLogger().error("{}: recording {}: {}", r.player(), result.text(), utf8(r.path()));
        });
    if (wait) finishSaves(true);
}

std::optional<SaveResult> BeousMod::save(std::shared_ptr<Recording> const& rec, std::string const& reason, Saved done) {
    if (mSaveTick != mTicks) mSaveTick = mTicks, mSaveUntil = Clock::now() + kSaveWait; // shared by a tick's files
    auto result = rec->finish(reason, mSaveUntil);
    if (result) {
        done(*rec, *result);
        return result;
    }
    getSelf().getLogger().info(
        "{}: still being written, {} MiB to go",
        utf8(rec->path().filename()),
        (rec->queued() + (1u << 20) - 1) >> 20
    );
    mSaving.push_back({rec, std::move(done)});
    return std::nullopt;
}

void BeousMod::finishSaves(bool wait) {
    for (auto it = mSaving.begin(); it != mSaving.end();) {
        auto result = wait ? std::optional(it->rec->finish({})) : it->rec->finish({}, Clock::time_point{});
        if (!result) {
            ++it;
            continue;
        }
        auto saving = std::move(*it);
        it          = mSaving.erase(it);
        saving.done(*saving.rec, *result);
    }
}

} // namespace beous
