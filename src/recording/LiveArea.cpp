#include "mod/BeousMod.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

#include "ll/api/service/Bedrock.h"
#include "mc/deps/core/utility/BinaryStream.h"
#include "mc/legacy/ActorRuntimeID.h"
#include "mc/legacy/ActorUniqueID.h"
#include "mc/network/Packet.h"
#include "mc/world/level/Level.h"

#include "recording/Packets.h"

namespace beous {

// ------------------------------------------------------------------ live area: block changes (/beous area)

// Returns true when the sending connection is itself a recording that already has these bytes (from another
// player's copy): its normal recording path must skip them.
bool BeousMod::captureArea(std::uint64_t key, int pid, std::string const& data, Clock::time_point now) {
    int x, z;
    if (!areaPacketXZ(pid, data, x, z)) return false;
    bool skipOwn = false;
    auto hash = std::hash<std::string_view>{}(data);
    std::vector<std::shared_ptr<Recording>> targets;
    {
        std::lock_guard lock(mMutex);
        auto            d = mConnDim.find(key);
        if (d == mConnDim.end()) return false;
        for (auto& [k, c] : mConns) {
            if (!c.recording || !c.area || !c.area->containsBlock(d->second, x, z)) continue;
            auto& seen = c.group ? c.group->seen : c.seen;
            if (k == key) {
                // The connection's own copy is recorded (and marked as recorded) by the normal path. Marking it here
                // made that path take it for a copy already written and drop it: block changes that reach the
                // recording only this way (UpdateSubChunkBlocks: /fill, explosions, world eaters) were lost.
                if (auto it = seen.find(hash); it != seen.end() && now - it->second < std::chrono::seconds(2))
                    skipOwn = true; // another player's copy is in already
                continue;
            }
            auto [it, fresh] = seen.try_emplace(hash, now);
            if (!fresh && now - it->second < std::chrono::seconds(2)) continue; // already in this recording
            it->second = now;
            targets.push_back(c.recording); // another player's copy
        }
    }
    for (auto& rec : targets) rec->packet(now, data);
    return skipOwn;
}

// ------------------------------------------------------------------ live area: packets about actors

// BDS shows the camera only the players near it. Anyone else inside the area is added to the recording here:
// AddPlayer as BDS itself builds it (Actor::tryCreateAddActorPacket), then what BDS sends about them (captureActor,
// onBroadcast), and RemoveActor when they leave the area or the server. If BDS starts showing such a player to the
// camera itself, ours is removed first so the replay never has the same player twice.

// ------------------------------------------------------------------ live area: everything that moves in it

// Every actor in the area (players, mobs, items, ...) is in the recording: either BDS shows it to the camera, or it
// is added here with the AddActor/AddPlayer that BDS itself builds (Actor::tryCreateAddActorPacket). What happens to
// them afterwards comes from BDS: broadcasts (onBroadcast) and what BDS sends about them to whoever is near
// (captureActor). Actors nobody is near do not move, so nothing is lost.

void BeousMod::captureActor(std::uint64_t key, std::uint64_t rid, std::string const& data, Clock::time_point now) {
    auto                                    h = std::hash<std::string_view>{}(data);
    std::vector<std::shared_ptr<Recording>> targets;
    {
        std::lock_guard lock(mMutex);
        for (auto& [k, c] : mConns) {
            if (k == key || !c.recording || !c.area || !c.areaActors.contains(rid)) continue;
            if (mCamRids.contains(rid)) continue; // a virtual camera
            bool shown = c.group ? c.group->present.contains(rid) : (c.bdsShown.contains(rid) || c.ours.contains(rid));
            if (!shown) continue; // not added yet: the next sync adds it
            auto& seen       = c.group ? c.group->seen : c.seen;
            auto [it, fresh] = seen.try_emplace(h, now);
            if (!fresh && now - it->second < std::chrono::seconds(2)) continue;
            it->second = now;
            targets.push_back(c.recording);
        }
    }
    for (auto& rec : targets) rec->packet(now, data);
}

void BeousMod::syncActors(Clock::time_point now) {
    struct Seen {
        Actor*        actor;
        std::uint64_t rid;
        std::int64_t  uid;
        int           dim, bx, bz;
    };
    auto level = ll::service::getLevel();
    if (!level) return;
    std::vector<Seen> actors;
    for (Actor* a : level->getRuntimeActorList()) {
        if (!a) continue;
        auto const& p = a->getPosition();
        Seen        s{
            a,
            a->getRuntimeID().rawID,
            a->getOrCreateUniqueID().rawID,
            a->getDimensionId().mValue,
            static_cast<int>(std::floor(p.x)),
            static_cast<int>(std::floor(p.z))
        };
        actors.push_back(s);
    }
    std::vector<std::pair<std::shared_ptr<Recording>, std::string>>                 out;
    std::vector<std::tuple<std::uint64_t, std::shared_ptr<Recording>, Actor*, std::uint64_t>> adds;
    {
        std::lock_guard lock(mMutex);
        // Not replaced by the actors alive now: falling gravel that landed just before this had its RemoveActor
        // dropped (unknown id) and stayed in the recording, floating (2026-12-17).
        for (auto& s : actors) mUniqueToRuntime[s.uid] = {s.rid, now};
        if (mTicks % 200 == 0)
            std::erase_if(mUniqueToRuntime, [&](auto const& e) { return now - e.second.seen > std::chrono::seconds(10); });
        for (auto& [k, c] : mConns) {
            if (!c.recording || !c.area) continue;
            std::unordered_set<std::uint64_t> inside;
            for (auto& s : actors) {
                if (s.rid == c.cameraRid || mCamRids.contains(s.rid) || !c.area->containsBlock(s.dim, s.bx, s.bz)) continue;
                inside.insert(s.rid);
                if (c.ours.contains(s.rid) || c.unshowable.contains(s.rid)) continue;
                if (c.group ? c.group->present.contains(s.rid) : c.bdsShown.contains(s.rid)) continue;
                c.ours[s.rid] = {s.uid};
                if (c.group) c.group->present[s.rid].insert(0);
                adds.emplace_back(k, c.recording, s.actor, s.rid);
            }
            for (auto it = c.ours.begin(); it != c.ours.end();) { // gone, or out of the area
                if (inside.contains(it->first)) {
                    ++it;
                    continue;
                }
                bool still = false; // a camera still shows it: only our part goes
                if (c.group)
                    if (auto pr = c.group->present.find(it->first); pr != c.group->present.end()) {
                        pr->second.erase(0);
                        still = !pr->second.empty();
                        if (!still) c.group->present.erase(pr);
                    }
                if (!still) out.emplace_back(c.recording, removeActorBytes(it->second.uid));
                it = c.ours.erase(it);
            }
            c.areaActors.swap(inside);
        }
    }
    std::vector<std::pair<std::uint64_t, std::uint64_t>> failed;
    for (auto& [k, rec, actor, rid] : adds) {
        auto packet = actor->tryCreateAddActorPacket();
        if (!packet) {
            failed.emplace_back(k, rid); // not something clients are shown
            continue;
        }
        std::string bytes;
        putVarUInt(bytes, static_cast<std::uint32_t>(packet->getId()) & 1023);
        BinaryStream stream(bytes);
        packet->write(stream);
        rec->packet(now, bytes);
    }
    if (!failed.empty()) {
        std::lock_guard lock(mMutex);
        for (auto& [k, rid] : failed)
            if (auto it = mConns.find(k); it != mConns.end()) {
                it->second.ours.erase(rid);
                it->second.unshowable.insert(rid);
                if (it->second.group)
                    if (auto pr = it->second.group->present.find(rid); pr != it->second.group->present.end()) {
                        pr->second.erase(0);
                        if (pr->second.empty()) it->second.group->present.erase(pr);
                    }
            }
    }
    for (auto& [rec, bytes] : out) rec->packet(now, bytes);
}

void BeousMod::onBroadcast(int dimId, int bx, int bz, std::uint64_t actorRid, Packet const& packet) {
    auto now = Clock::now();
    std::vector<std::shared_ptr<Recording>> targets;
    std::string                             bytes;
    {
        std::lock_guard lock(mMutex);
        for (auto& [k, c] : mConns)
            if (c.recording && c.area && c.area->containsBlock(dimId, bx, bz) && (!actorRid || actorRid != c.cameraRid)
                && !mCamRids.contains(actorRid))
                targets.push_back(c.recording);
        if (targets.empty()) return;
        putVarUInt(bytes, static_cast<std::uint32_t>(packet.getId()) & 1023);
        BinaryStream stream(bytes);
        packet.write(stream);
        auto h = std::hash<std::string_view>{}(bytes);
        targets.clear();
        for (auto& [k, c] : mConns) {
            if (!c.recording || !c.area || !c.area->containsBlock(dimId, bx, bz)) continue;
            if (actorRid && (actorRid == c.cameraRid || mCamRids.contains(actorRid))) continue;
            if (c.group && actorRid && !c.group->present.contains(actorRid)) continue; // not in the recording yet
            auto& seen       = c.group ? c.group->seen : c.seen;
            auto [it, fresh] = seen.try_emplace(h, now);
            if (!fresh && now - it->second < std::chrono::seconds(2)) continue;
            it->second = now;
            targets.push_back(c.recording);
        }
        if (!targets.empty()) ++mBroadcastCounts[static_cast<int>(packet.getId()) & 1023];
    }
    for (auto& rec : targets) rec->packet(now, bytes);
}

} // namespace beous
