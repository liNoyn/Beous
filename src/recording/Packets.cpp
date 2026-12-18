#include "recording/Packets.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace beous {

// Packets BDS sends about blocks, with where they happen. Sent to whoever is near; a copy goes into each recording
// whose live area contains the place, once (the same bytes go to several players). Positions carry no dimension:
// the receiving player's dimension decides.
bool isAreaPacket(int pid) {
    switch (pid) {
    case 21:  // UpdateBlock
    case 25:  // LevelEvent (block break particles, ...)
    case 26:  // BlockEvent (chest lid, ...)
    case 56:  // BlockActorData (signs, chests, ...)
    case 123: // LevelSoundEvent
    case 172: // UpdateSubChunkBlocks
        return true;
    default:
        return false;
    }
}

// x and z in blocks. Checked against recorded packets (2026-11-14): UpdateBlock parses to the end, the others start
// with the position.
bool areaPacketXZ(int pid, std::string_view data, int& x, int& z) {
    std::size_t   i = 0, n;
    std::uint32_t u;
    auto          uv = [&]() {
        if (i > data.size() || !readVarUInt(data.substr(i), u, n)) return false;
        i += n;
        return true;
    };
    auto sv = [&](int& out) {
        if (!uv()) return false;
        out = static_cast<int>((u >> 1) ^ (0u - (u & 1)));
        return true;
    };
    auto f32 = [&](int& out) {
        if (i + 4 > data.size()) return false;
        float f;
        std::memcpy(&f, data.data() + i, 4);
        i += 4;
        if (!std::isfinite(f)) return false;
        out = static_cast<int>(std::floor(f));
        return true;
    };
    if (!uv()) return false; // header
    int y;
    switch (pid) {
    case 21:
    case 26:
    case 56:
    case 172:
        return sv(x) && uv() && sv(z);
    case 25:
        return sv(y) && f32(x) && f32(y) && f32(z);
    case 123:
        return uv() && f32(x) && f32(y) && f32(z);
    default:
        return false;
    }
}

std::string removeActorBytes(std::int64_t uniqueId) {
    std::string   out;
    std::uint64_t z = (static_cast<std::uint64_t>(uniqueId) << 1) ^ static_cast<std::uint64_t>(uniqueId >> 63);
    putVarUInt(out, 14);
    while (z > 0x7f) {
        out.push_back(static_cast<char>((z & 0x7f) | 0x80));
        z >>= 7;
    }
    out.push_back(static_cast<char>(z));
    return out;
}

// AddPlayer: uuid (16 bytes), name, then the runtime id.
bool addPlayerRuntimeId(std::string_view data, std::uint64_t& rid) {
    std::size_t   i = 0, n;
    std::uint32_t u;
    if (!readVarUInt(data, u, n)) return false;
    i = n + 16;
    if (i > data.size() || !readVarUInt(data.substr(i), u, n)) return false;
    i += n + u; // name
    rid = 0;
    for (int shift = 0; shift < 70 && i < data.size(); shift += 7) {
        auto b = static_cast<std::uint8_t>(data[i++]);
        rid |= static_cast<std::uint64_t>(b & 0x7f) << shift;
        if (!(b & 0x80)) return true;
    }
    return false;
}

// RemoveActor: the unique id.
bool removeActorUniqueId(std::string_view data, std::int64_t& uid) {
    std::size_t   i = 0, n;
    std::uint32_t u;
    if (!readVarUInt(data, u, n)) return false;
    i = n;
    std::uint64_t z = 0;
    for (int shift = 0; shift < 70 && i < data.size(); shift += 7) {
        auto b = static_cast<std::uint8_t>(data[i++]);
        z |= static_cast<std::uint64_t>(b & 0x7f) << shift;
        if (!(b & 0x80)) {
            uid = static_cast<std::int64_t>((z >> 1) ^ (0 - (z & 1)));
            return true;
        }
    }
    return false;
}

std::uint64_t readVarUInt64(std::string_view data, std::size_t& i, bool& ok) {
    std::uint64_t v = 0;
    for (int shift = 0; shift < 70 && i < data.size(); shift += 7) {
        auto b = static_cast<std::uint8_t>(data[i++]);
        v |= static_cast<std::uint64_t>(b & 0x7f) << shift;
        if (!(b & 0x80)) {
            ok = true;
            return v;
        }
    }
    ok = false;
    return 0;
}

// The runtime id an actor packet is about (the first field, after the action for Animate).
bool actorPacketRuntimeId(int pid, std::string_view data, std::uint64_t& rid) {
    switch (pid) {
    case 17:  // TakeItemActor (the item)
    case 18:  // MoveActorAbsolute
    case 27:  // ActorEvent
    case 29:  // UpdateAttributes
    case 31:  // MobEquipment
    case 32:  // MobArmorEquipment
    case 39:  // SetActorData
    case 40:  // SetActorMotion
    case 44:  // Animate
    case 111: // MoveActorDelta
        break;
    default:
        return false;
    }
    std::size_t   i = 0;
    bool          ok;
    readVarUInt64(data, i, ok); // header
    if (!ok) return false;
    if (pid == 44) {
        readVarUInt64(data, i, ok); // action
        if (!ok) return false;
    }
    rid = readVarUInt64(data, i, ok);
    return ok;
}

// AddActor / AddItemActor: unique id, then runtime id. AddPlayer: see addPlayerRuntimeId.
bool addedRuntimeId(int pid, std::string_view data, std::uint64_t& rid) {
    if (pid == 12) return addPlayerRuntimeId(data, rid);
    if (pid != 13 && pid != 15) return false;
    std::size_t i = 0;
    bool        ok;
    readVarUInt64(data, i, ok); // header
    if (!ok) return false;
    readVarUInt64(data, i, ok); // unique id
    if (!ok) return false;
    rid = readVarUInt64(data, i, ok);
    return ok;
}

} // namespace beous
