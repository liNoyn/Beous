#include "mod/BeousMod.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "ll/api/service/Bedrock.h"
#include "mc/deps/core/utility/BinaryStream.h"
#include "mc/legacy/ActorRuntimeID.h"
#include "mc/world/level/ChunkPos.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/dimension/Dimension.h"

#include "recording/ChunkPackets.h"
#include "recording/Packets.h"

namespace beous {

// ------------------------------------------------------------------ several virtual cameras, one recording

// /beous grid: the area is split into tiles, one virtual camera each. Every camera is a real connection to BDS; the
// first one is the recording (game start, its own view), the others add the world they see: chunks, actors, block
// changes. Each actor is added once and removed only when no camera sees it any more; each chunk comes from one
// camera; packets two cameras both received are kept once; the cameras never see each other in the recording.
std::uint64_t groupChunkKey(int dim, int x, int z) {
    return (static_cast<std::uint64_t>(static_cast<std::uint8_t>(dim)) << 56)
         | (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x) & 0x0fffffffu) << 28)
         | (static_cast<std::uint32_t>(z) & 0x0fffffffu);
}

// World packets a secondary camera contributes. Everything else it receives (its own game start, inventory,
// player list, time, ...) the primary camera already has.
bool groupWorldPacket(int pid) {
    switch (pid) {
    case 12: case 13: case 14: case 15: case 17: case 18: case 19: case 21: case 22: case 25: case 26: case 27:
    case 29: case 31: case 32: case 39: case 40: case 41: case 44: case 56: case 58: case 111: case 123: case 165:
    case 172: case 174:
        return true;
    default:
        return false;
    }
}

// Under mMutex. True when `data` (sent to camera `key`) goes into the group's recording.
bool BeousMod::groupAccept(Conn& c, std::uint64_t key, int pid, std::string const& data, Clock::time_point now) {
    auto& g       = *c.group;
    bool  primary = key == g.primary;
    if (!primary && !groupWorldPacket(pid)) return false;
    std::uint64_t rid = 0;
    bool          hasRid = false;
    if (pid == 12 || pid == 13 || pid == 15) hasRid = addedRuntimeId(pid, data, rid);
    else if (pid == 19) {
        std::size_t i = 0;
        bool        ok;
        readVarUInt64(data, i, ok);
        rid    = readVarUInt64(data, i, ok);
        hasRid = ok;
    } else hasRid = actorPacketRuntimeId(pid, data, rid);
    if (pid == 14) {
        std::int64_t uid;
        if (!removeActorUniqueId(data, uid)) return primary;
        auto r = mUniqueToRuntime.find(uid);
        if (r == mUniqueToRuntime.end()) return primary;
        rid    = r->second.rid;
        hasRid = true;
    }
    if (hasRid) {
        if (mCamRids.contains(rid) && rid != c.cameraRid) return false; // another camera: never in the recording
        if (rid == c.cameraRid) return primary;                          // a camera itself: only the recorded one
        if (pid == 12 || pid == 13 || pid == 15) {
            // An actor can come and go between two syncActors: its id is known from here on.
            std::int64_t uid;
            if (pid != 12 && removeActorUniqueId(data, uid)) mUniqueToRuntime[uid] = {rid, now}; // same first field
            auto& who   = g.present[rid];
            bool  first = who.empty();
            who.insert(key);
            return first;
        }
        if (pid == 14) {
            auto it = g.present.find(rid);
            if (it == g.present.end()) return false;
            it->second.erase(key);
            if (!it->second.empty()) return false; // another camera still sees it
            g.present.erase(it);
            return true;
        }
    }
    if (pid == 58 || pid == 174) { // each chunk from one camera
        Reader8 r{data};
        r.uv();
        int x, z, dim;
        if (pid == 58) {
            x   = static_cast<int>(r.sv());
            z   = static_cast<int>(r.sv());
            dim = static_cast<int>(r.sv());
        } else {
            r.byte(); // cache flag
            dim = static_cast<int>(r.sv());
            x   = static_cast<int>(r.le32());
            r.le32();
            z = static_cast<int>(r.le32());
        }
        if (!r.ok) return primary;
        auto k = groupChunkKey(dim, x, z);
        if (pid == 58) {
            auto [it, fresh] = g.chunkOwner.try_emplace(k, key);
            if (!fresh && it->second != key) return false;
            it->second = key;
            return true;
        }
        auto it = g.chunkOwner.find(k);
        return it != g.chunkOwner.end() && it->second == key;
    }
    // The same block change / movement seen by two cameras: once.
    auto h           = std::hash<std::string_view>{}(data);
    auto [it, fresh] = g.seen.try_emplace(h, now);
    if (!fresh && now - it->second < std::chrono::seconds(2)) return false;
    it->second = now;
    return true;
}

// Under mMutex. What the primary camera of a group receives, kept for carryOver.
void BeousMod::noteGroupPacket(Group& g, int pid, std::string const& data, std::uint64_t cameraRid, Clock::time_point now) {
    constexpr std::size_t kMaxStart = 64u << 20;
    if (!g.startDone) {
        if (g.startBytes + data.size() > kMaxStart) { // not a game start we can keep: parts start the cameras again
            g.startPackets.clear();
            g.startDone = true;
        } else {
            g.startPackets.emplace_back(now, data);
            g.startBytes += data.size();
            if (pid == 2) { // PlayStatus (big-endian status): 3 = PlayerSpawn, the end of the game start
                std::size_t i = 0;
                bool        ok;
                readVarUInt64(data, i, ok);
                if (ok && i + 4 <= data.size() && !data[i] && !data[i + 1] && !data[i + 2]
                    && static_cast<std::uint8_t>(data[i + 3]) == 3)
                    g.startDone = true;
            }
        }
    }
    switch (pid) {
    case 10:  // SetTime
    case 43:  // SetSpawnPosition
    case 60:  // SetDifficulty
    case 62:  // SetPlayerGameType
    case 72:  // GameRulesChanged
    case 121: // NetworkChunkPublisherUpdate
    case 187: // UpdateAbilities
    case 188: // UpdateAdventureSettings
        g.lastState[pid] = data;
        break;
    case 19: { // MovePlayer of the camera itself (where it was put)
        std::size_t i = 0;
        bool        ok;
        readVarUInt64(data, i, ok);
        auto rid = ok ? readVarUInt64(data, i, ok) : 0;
        if (ok && rid == cameraRid) g.lastState[19] = data;
        break;
    }
    case 63: // PlayerList
        if (g.playerList.size() < 4096) g.playerList.push_back(data);
        break;
    default:
        break;
    }
}

// A part that is long or large enough continues in a new file with the same cameras (no new login): the file starts
// with the game start the primary camera received, the state it has now (where it is, its game mode, the chunk
// publisher, time, ...), the player list, the actors the recording shows and, over the next ticks, every chunk the
// recording has, as the world holds it now (runCarry). False: not possible, the cameras are started again.
bool BeousMod::carryOver(Session& s) {
    auto level = ll::service::getLevel();
    if (!level || !level->getDimension(s.dim).lock()) return false;
    auto                             now = Clock::now();
    std::shared_ptr<Recording>       old, rec;
    std::vector<std::uint64_t>       actors;
    std::vector<std::pair<int, int>> chunks;
    std::string                      spawn;
    std::size_t                      spawnAfter = 0;
    {
        std::lock_guard lock(mMutex);
        auto            g = s.group;
        if (!g || !g->rec || !g->startDone || g->startPackets.empty() || g->lost) return false;
        auto primary = mConns.find(g->primary);
        if (primary == mConns.end() || primary->second.player.empty()) return false;
        old     = g->rec;
        g->part = s.part + 1;
        Pending start0;
        start0.first = now;
        // Without the chunks the camera got at the world spawn: written at one moment together with where the camera
        // is now, they would come after its chunk publisher moved, and the converter would wait for them in vain.
        // PlayStatus PlayerSpawn waits for the terrain (runCarry): the converter starts the replay at the spawn, with
        // the chunks announced before it.
        for (auto& [at, data] : g->startPackets) {
            std::size_t i = 0;
            bool        ok;
            auto        pid = static_cast<int>(readVarUInt64(data, i, ok) & 1023);
            if (ok && (pid == kLevelChunk || pid == kSubChunk)) continue;
            if (ok && pid == 2 && i + 4 <= data.size() && static_cast<std::uint8_t>(data[i + 3]) == 3) {
                spawn = data;
                continue;
            }
            start0.packets.emplace_back(now, data);
        }
        try {
            rec = start(primary->second.player, start0, g.get());
        } catch (std::exception const& e) {
            g->part = s.part;
            getSelf().getLogger().error("{}: cannot create the file for the next part: {}", s.name, e.what());
            return false;
        }
        rec->event(now, nlohmann::json{{"e", "carried_over"}, {"fromPart", s.part}});
        for (auto& data : g->playerList) rec->packet(now, data);
        for (int pid : {62, 187, 188, 43, 60, 72, 10, 19, 121})
            if (auto it = g->lastState.find(pid); it != g->lastState.end()) rec->packet(now, it->second);
        for (auto& [rid, who] : g->present) actors.push_back(rid);
        // Only the area the session records: the chunks a camera got at the world spawn before it was put in place
        // are outside its chunk publisher now, and the converter would wait for them in vain.
        auto sign28 = [](std::uint32_t v) { return static_cast<int>(v << 4) >> 4; };
        int  ccx = static_cast<int>(std::floor(s.x)) >> 4, ccz = static_cast<int>(std::floor(s.z)) >> 4;
        auto inArea = [&](int x, int z) {
            return s.kind == "grid" ? s.area.containsChunk(s.dim, x, z)
                                    : std::abs(x - ccx) <= s.radius && std::abs(z - ccz) <= s.radius;
        };
        for (auto& [k, owner] : g->chunkOwner) {
            if (static_cast<int>(k >> 56) != static_cast<int>(static_cast<std::uint8_t>(s.dim))) continue;
            int x = sign28(static_cast<std::uint32_t>((k >> 28) & 0x0fffffffu));
            int z = sign28(static_cast<std::uint32_t>(k & 0x0fffffffu));
            if (inArea(x, z)) chunks.emplace_back(x, z);
        }
        // Nearest the camera first. Only the chunks around it come before PlayerSpawn, as at a real join: the
        // converter's translator stalls with the whole area (thousands of chunks) before the spawn.
        int px = s.kind == "grid" ? (s.area.cx0 + s.area.cx1) / 2 : ccx, pz = s.kind == "grid" ? (s.area.cz0 + s.area.cz1) / 2 : ccz;
        if (auto it = g->lastState.find(19); it != g->lastState.end()) { // MovePlayer: id, runtime id, position
            auto&       d = it->second;
            std::size_t i = 0;
            bool        ok;
            readVarUInt64(d, i, ok);
            if (ok) readVarUInt64(d, i, ok);
            if (ok && i + 12 <= d.size()) {
                float fx, fz;
                std::memcpy(&fx, d.data() + i, 4);
                std::memcpy(&fz, d.data() + i + 8, 4);
                if (std::isfinite(fx) && std::isfinite(fz)) {
                    px = static_cast<int>(std::floor(fx)) >> 4;
                    pz = static_cast<int>(std::floor(fz)) >> 4;
                }
            }
        }
        auto away = [&](std::pair<int, int> const& c) { return std::max(std::abs(c.first - px), std::abs(c.second - pz)); };
        std::stable_sort(chunks.begin(), chunks.end(), [&](auto const& a, auto const& b) { return away(a) < away(b); });
        spawnAfter = static_cast<std::size_t>(
            std::count_if(chunks.begin(), chunks.end(), [&](auto const& c) { return away(c) <= VirtualClient::kJoinRadius; })
        );
        if (!spawnAfter) spawnAfter = std::min<std::size_t>(chunks.size(), 1);
        for (auto& [k, c] : mConns)
            if (c.recording == old) c.recording = rec;
        g->rec = rec;
        g->seen.clear();
        g->coverageChecked = false;
        s.part             = g->part;
    }
    int added = 0;
    for (auto rid : actors) {
        auto* actor = level->getRuntimeEntity(ActorRuntimeID{rid}, false);
        if (!actor) continue;
        auto packet = actor->tryCreateAddActorPacket();
        if (!packet) continue;
        std::string bytes;
        putVarUInt(bytes, static_cast<std::uint32_t>(packet->getId()) & 1023);
        BinaryStream stream(bytes);
        packet->write(stream);
        rec->packet(now, bytes);
        ++added;
    }
    savePart(s, s.part - 1, old, {});
    getSelf().getLogger().info(
        "{}: cameras stay; continuing as part {} ({} entities, {} terrain chunks to carry over)",
        s.name,
        s.part,
        added,
        chunks.size()
    );
    s.partStarted = now;
    mCarry.push_back({rec, s.name, s.dim, std::move(chunks), 0, 0, 0, now, std::move(spawn), spawnAfter});
    return true;
}

// The terrain of carried-over parts: a few milliseconds of every tick.
void BeousMod::runCarry() {
    if (mCarry.empty()) return;
    auto  level    = ll::service::getLevel();
    auto  deadline = Clock::now() + std::chrono::milliseconds(8);
    auto& job      = mCarry.front();
    auto  dim      = level ? level->getDimension(job.dim).lock() : nullptr;
    bool  stop     = !dim || job.rec->stopped();
    if (!stop) {
        auto& source = *dim->mChunkSource;
        while (job.next < job.chunks.size() && Clock::now() < deadline) {
            auto [x, z] = job.chunks[job.next++];
            auto lc     = source.getExistingChunk(ChunkPos{x, z});
            if (!lc || lc->mLoadState->load() < ChunkState::DecorationPostProcessed) {
                ++job.missing;
                continue;
            }
            auto packets = buildChunkPackets(*dim, job.dim, *lc, x, z);
            auto at      = Clock::now();
            job.rec->packet(at, packets.level);
            job.rec->packet(at, packets.sub);
            ++job.written;
            if (job.next >= job.spawnAfter && !job.spawn.empty()) job.rec->packet(at, std::exchange(job.spawn, {}));
        }
    }
    if (stop || job.next >= job.chunks.size()) {
        if (!job.spawn.empty()) job.rec->packet(Clock::now(), std::exchange(job.spawn, {}));
        // Cut short: the part after this one takes all the terrain again (carryOver, or a new login).
        if (stop && job.next < job.chunks.size())
            getSelf().getLogger().warn(
                "{}: that part ended with {} of {} terrain chunks carried over", job.name, job.written, job.chunks.size()
            );
        else getSelf().getLogger().info(
            "{}: terrain carried over to the next part ({} chunks, {} not loaded, {} s)",
            job.name,
            job.written,
            job.missing,
            std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - job.started).count()
        );
        mCarry.pop_front();
    }
}

} // namespace beous
