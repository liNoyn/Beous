#include "mod/BeousMod.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "mc/deps/core/utility/BinaryStream.h"
#include "mc/network/Packet.h"
#include "mc/network/packet/PlayerListPacket.h"

#include "recording/Packets.h"

namespace beous {

// ------------------------------------------------------------------ hiding the virtual cameras from real players

// What BDS sends to a real player about a virtual camera never leaves: its AddPlayer and everything about its actor,
// its row in the player list, the "joined"/"left" messages. The cameras' own connections are not touched.
// Returns: 0 send as is, 1 drop, 2 send `replacement` instead.
int BeousMod::hideCameras(std::uint64_t key, Packet const& packet, std::string const& data, std::string& replacement, bool ownRecording) {
    auto index = camIndex();
    if (index->names.empty()) return 0;
    // what a camera itself receives is never changed; its own recording hides the other cameras and keeps itself
    auto own = index->own.find(key);
    if (own != index->own.end() && !ownRecording) return 0;
    std::uint64_t     ownRid  = own != index->own.end() ? own->second.first : 0;
    std::string const none;
    std::string const& ownName = own != index->own.end() ? own->second.second : none;
    if (own != index->own.end() && index->names.size() == 1) return 0; // no other camera
    auto isCam = [&](std::uint64_t r) { return r != 0 && r != ownRid && index->rids.contains(r); };
    auto isCamName = [&](std::string const& n) {
        return n != ownName && std::find(index->names.begin(), index->names.end(), n) != index->names.end();
    };
    int           pid = packetId(data);
    std::uint64_t rid;
    switch (pid) {
    case 12: // AddPlayer
        return addPlayerRuntimeId(data, rid) && isCam(rid) ? 1 : 0;
    case 19: { // MovePlayer
        std::size_t i = 0;
        bool        ok;
        readVarUInt64(data, i, ok);
        rid = readVarUInt64(data, i, ok);
        return ok && isCam(rid) ? 1 : 0;
    }
    case 14: { // RemoveActor (unique id)
        std::int64_t uid;
        if (!removeActorUniqueId(data, uid)) return 0;
        std::lock_guard lock(mMutex);
        auto            r = mUniqueToRuntime.find(uid);
        return r != mUniqueToRuntime.end() && isCam(r->second.rid) ? 1 : 0;
    }
    case 9: // Text: "<camera> joined / left the game"
        if (data.find("multiplayer.player.") == std::string::npos) return 0;
        for (auto& n : index->names)
            if (n != ownName && data.find(n) != std::string::npos) return 1;
        return 0;
    case 63: { // PlayerList: take the cameras' rows out
        if (static_cast<int>(packet.getId()) != 63) return 0;
        auto& list    = const_cast<PlayerListPacket&>(static_cast<PlayerListPacket const&>(packet));
        auto& entries = list.mEntries.get();
        bool  any     = false;
        for (auto& e : entries) {
            if (auto* add = std::get_if<PlayerListPacketPayload::AddEntry>(&e)) {
                if (isCamName(add->mName.get())) {
                    std::lock_guard lock(mCamMutex);
                    mCamUuids.insert({add->mUUID->a, add->mUUID->b});
                    any = true;
                }
            } else if (auto* rm = std::get_if<PlayerListPacketPayload::RemoveEntry>(&e)) {
                std::lock_guard lock(mCamMutex);
                if (mCamUuids.contains({rm->mUUID->a, rm->mUUID->b})) any = true;
            }
        }
        if (!any) return 0;
        // Copy the rows to keep (the entries' move-assignment is not exported, so no erase).
        std::vector<PlayerListPacketPayload::Entry> keep;
        for (auto const& e : entries) {
            bool camera;
            if (auto* add = std::get_if<PlayerListPacketPayload::AddEntry>(&e)) {
                camera = isCamName(add->mName.get());
            } else {
                auto&           rm = std::get<PlayerListPacketPayload::RemoveEntry>(e);
                std::lock_guard lock(mCamMutex);
                camera = mCamUuids.contains({rm.mUUID->a, rm.mUUID->b});
            }
            if (!camera) keep.push_back(e);
        }
        if (keep.empty()) return 1;
        auto saved = std::move(entries);
        entries    = std::move(keep);
        std::uint32_t header;
        std::size_t   n;
        readVarUInt(data, header, n);
        replacement = data.substr(0, n);
        BinaryStream stream(replacement);
        packet.write(stream);
        entries = std::move(saved);
        return 2;
    }
    default:
        if (actorPacketRuntimeId(pid, data, rid) && isCam(rid)) return 1;
        return 0;
    }
}

// Rebuilt by tickCams when the cameras change. Until every camera's runtime id is known (a camera that is still
// logging in), the send hook builds it again itself, so nothing about a joining camera slips through.
std::shared_ptr<BeousMod::CamIndex const> BeousMod::camIndex() {
    {
        std::lock_guard lock(mIndexMutex);
        if (mIndex->complete) return mIndex;
    }
    std::lock_guard lock(mCamMutex);
    rebuildCamIndex();
    std::lock_guard index(mIndexMutex);
    return mIndex;
}

void BeousMod::rebuildCamIndex() {
    auto next = std::make_shared<CamIndex>();
    for (auto& c : mCams) {
        auto r = c.client->runtimeId();
        if (r) next->rids.insert(r);
        else next->complete = false;
        next->own[c.client->hash()] = {r, c.client->name()};
        next->names.push_back(c.client->name());
    }
    std::lock_guard lock(mIndexMutex);
    mIndex = std::move(next);
}

} // namespace beous
