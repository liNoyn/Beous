#include "recording/TerrainFill.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "mc/deps/core/utility/ReadOnlyBinaryStream.h"
#include "mc/network/MinecraftPacketIds.h"
#include "mc/network/MinecraftPackets.h"
#include "mc/network/packet/SubChunkRequestPacket.h"

#include "mod/BeousMod.h"

namespace beous {

// SubChunkRequest body (no header) as the client sends it: dimension, offsets, center. The offset count encoding is
// chosen once by reading our own bytes back with BDS's parser (see encodeChecked), so a wrong guess is never sent.
std::string encodeRequest(FillRequest const& r, bool varCount) {
    std::string out;
    putVarUInt(out, (static_cast<std::uint32_t>(r.dimension) << 1) ^ static_cast<std::uint32_t>(r.dimension >> 31));
    auto le32 = [&](std::uint32_t u) {
        out.push_back(static_cast<char>(u));
        out.push_back(static_cast<char>(u >> 8));
        out.push_back(static_cast<char>(u >> 16));
        out.push_back(static_cast<char>(u >> 24));
    };
    if (varCount) putVarUInt(out, static_cast<std::uint32_t>(r.sections.size()));
    else le32(static_cast<std::uint32_t>(r.sections.size()));
    for (int s : r.sections) {
        out.push_back(0);
        out.push_back(static_cast<char>(s));
        out.push_back(0);
    }
    le32(static_cast<std::uint32_t>(r.x));
    le32(static_cast<std::uint32_t>(r.y));
    le32(static_cast<std::uint32_t>(r.z));
    return out;
}

// true when BDS reads these bytes back as exactly this request.
bool readsBack(std::string const& body, FillRequest const& r) {
    auto packet = MinecraftPackets::createPacket(MinecraftPacketIds::SubChunkRequestPacket);
    if (!packet) return false;
    ReadOnlyBinaryStream stream(body, false);
    if (!packet->read(stream)) return false;
    auto const& req = static_cast<SubChunkRequestPacket const&>(*packet);
    auto const& c   = req.mCenterPos.get();
    if (req.mDimensionType->mValue != r.dimension || c.x != r.x || c.y != r.y || c.z != r.z) return false;
    auto const& offsets = req.mSubChunkPosOffsets.get();
    if (offsets.size() != r.sections.size()) return false;
    for (std::size_t i = 0; i < offsets.size(); ++i)
        if (offsets[i].mX != 0 || offsets[i].mY != r.sections[i] || offsets[i].mZ != 0) return false;
    return true;
}

std::optional<std::string> BeousMod::encodeChecked(FillRequest const& r) {
    int mode = mRequestEncoding.load(); // 0 unknown, 1 uint32 LE count, 2 varint count, -1 neither works
    if (mode < 0) return std::nullopt;
    std::vector<int> tries = mode ? std::vector<int>{mode} : std::vector<int>{1, 2};
    for (int m : tries) {
        auto body = encodeRequest(r, m == 2);
        if (readsBack(body, r)) {
            if (!mode) {
                mRequestEncoding = m;
                getSelf().getLogger().info("Terrain fill: the request format is confirmed (count as {})", m == 2 ? "varint" : "uint32");
            }
            std::string raw;
            putVarUInt(raw, kSubChunkRequest);
            return raw + body;
        }
    }
    if (!mode) {
        mRequestEncoding = -1;
        getSelf().getLogger().error("Terrain fill: BDS cannot read the request, so filling stops");
    }
    return std::nullopt;
}

} // namespace beous
