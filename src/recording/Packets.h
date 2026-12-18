// Packets as bytes: ids, varints, and the few fields Beous reads from packets about blocks and actors.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace beous {

constexpr int kNetworkSettings        = 143;
constexpr int kServerToClientHandshake = 3;
constexpr int kClientCacheStatus      = 129;
constexpr int kRequestNetworkSettings = 193;
constexpr int kLevelChunk             = 58;
constexpr int kSubChunk               = 174;
constexpr int kSubChunkRequest        = 175;

inline bool readVarUInt(std::string_view data, std::uint32_t& value, std::size_t& size) {
    value = 0;
    for (std::size_t i = 0; i < data.size() && i < 5; ++i) {
        auto b = static_cast<std::uint8_t>(data[i]);
        value |= static_cast<std::uint32_t>(b & 0x7f) << (7 * i);
        if (!(b & 0x80)) {
            size = i + 1;
            return true;
        }
    }
    return false;
}

inline int packetId(std::string_view data) {
    std::uint32_t v;
    std::size_t   n;
    return readVarUInt(data, v, n) ? static_cast<int>(v & 1023) : -1;
}

inline void putVarUInt(std::string& out, std::uint32_t v) {
    while (v > 0x7f) {
        out.push_back(static_cast<char>((v & 0x7f) | 0x80));
        v >>= 7;
    }
    out.push_back(static_cast<char>(v));
}

inline void putBE32(std::string& out, std::uint32_t v) {
    out.push_back(static_cast<char>(v >> 24));
    out.push_back(static_cast<char>(v >> 16));
    out.push_back(static_cast<char>(v >> 8));
    out.push_back(static_cast<char>(v));
}

inline std::string base64(std::string_view in) {
    static constexpr char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string           out;
    out.reserve((in.size() + 2) / 3 * 4);
    std::size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        std::uint32_t v = (std::uint8_t(in[i]) << 16) | (std::uint8_t(in[i + 1]) << 8) | std::uint8_t(in[i + 2]);
        out += {t[v >> 18], t[(v >> 12) & 63], t[(v >> 6) & 63], t[v & 63]};
    }
    if (i + 1 == in.size()) {
        std::uint32_t v = std::uint8_t(in[i]) << 16;
        out += {t[v >> 18], t[(v >> 12) & 63], '=', '='};
    } else if (i + 2 == in.size()) {
        std::uint32_t v = (std::uint8_t(in[i]) << 16) | (std::uint8_t(in[i + 1]) << 8);
        out += {t[v >> 18], t[(v >> 12) & 63], t[(v >> 6) & 63], '='};
    }
    return out;
}

inline void putZigZag(std::string& out, int v) {
    putVarUInt(out, (static_cast<std::uint32_t>(v) << 1) ^ static_cast<std::uint32_t>(v >> 31));
}

inline void putLE32(std::string& out, std::int32_t v) {
    auto u = static_cast<std::uint32_t>(v);
    out.push_back(static_cast<char>(u));
    out.push_back(static_cast<char>(u >> 8));
    out.push_back(static_cast<char>(u >> 16));
    out.push_back(static_cast<char>(u >> 24));
}

struct Reader8 {
    std::string_view d;
    std::size_t      i  = 0;
    bool             ok = true;
    std::uint64_t    uv() {
        std::uint64_t v = 0;
        for (int sh = 0; sh < 70; sh += 7) {
            if (i >= d.size()) {
                ok = false;
                return 0;
            }
            auto b = static_cast<std::uint8_t>(d[i++]);
            v |= static_cast<std::uint64_t>(b & 0x7f) << sh;
            if (!(b & 0x80)) return v;
        }
        ok = false;
        return 0;
    }
    std::int64_t sv() {
        auto u = uv();
        return static_cast<std::int64_t>((u >> 1) ^ (0 - (u & 1)));
    }
    std::uint8_t byte() {
        if (i >= d.size()) {
            ok = false;
            return 0;
        }
        return static_cast<std::uint8_t>(d[i++]);
    }
    std::uint32_t le32() {
        std::uint32_t v = 0;
        for (int k = 0; k < 4; ++k) v |= static_cast<std::uint32_t>(byte()) << (8 * k);
        return v;
    }
};

bool isAreaPacket(int pid);
bool actorPacketRuntimeId(int pid, std::string_view data, std::uint64_t& rid);
bool addedRuntimeId(int pid, std::string_view data, std::uint64_t& rid);
bool addPlayerRuntimeId(std::string_view data, std::uint64_t& rid);
bool removeActorUniqueId(std::string_view data, std::int64_t& uid);
std::string removeActorBytes(std::int64_t uniqueId);
bool areaPacketXZ(int pid, std::string_view data, int& x, int& z);

std::uint64_t readVarUInt64(std::string_view data, std::size_t& i, bool& ok);

} // namespace beous
