#include "recording/ChunkPackets.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "mc/deps/core/string/HashedString.h"
#include "mc/deps/core/utility/BinaryStream.h"
#include "mc/util/VarIntDataOutput.h"
#include "mc/world/item/SaveContextFactory.h"
#include "mc/world/level/SubChunkPos.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/chunk/LevelChunk.h"
#include "mc/world/level/chunk/SubChunk.h"
#include "mc/world/level/dimension/Dimension.h"

#include "recording/Packets.h"

namespace beous {

ChunkPackets buildChunkPackets(Dimension& dim, int dimId, LevelChunk& lc, int cx, int cz) {
    static Block const* air = [] {
        auto b = Block::tryGetFromRegistry(HashedString{"minecraft:air"});
        return b ? b.as_ptr() : nullptr;
    }();
    int   minIndex = dim.mHeightRange->mMin >> 4;
    auto& subs     = lc.mSubChunks.get();
    std::vector<std::string> data(subs.size());
    std::vector<bool>        empty(subs.size(), true);
    int                      top = -1;
    auto                     ctx = SaveContextFactory::createNetworkSaveContext();
    for (std::size_t i = 0; i < subs.size(); ++i) {
        auto& s = subs[i];
        if (!s.mBlocksReadPtr[0] || (air && s.isUniform(*air))) continue;
        empty[i] = false;
        top      = static_cast<int>(i);
        BinaryStream     bs(data[i]);
        VarIntDataOutput out(bs);
        s.serialize(out, true);
        lc.serializeBlockEntitiesForSubChunk(out, SubChunkPos{cx, minIndex + static_cast<int>(i), cz}, *ctx);
    }
    ChunkPackets p;
    // Like BDS: up to one section above the highest one that is not all air (that one is answered "all air").
    p.sections = std::max(1, std::min(top + 2, static_cast<int>(subs.size())));
    // LevelChunk: x, z, dimension, 0 sections + request mode with the highest section, no cache, biomes + border.
    std::string biomes;
    {
        BinaryStream     bs(biomes);
        VarIntDataOutput out(bs);
        lc.serializeBiomes(out);
    }
    biomes.push_back(0); // no border blocks
    putVarUInt(p.level, kLevelChunk);
    putZigZag(p.level, cx);
    putZigZag(p.level, cz);
    putZigZag(p.level, dimId);
    putVarUInt(p.level, 0);
    p.level.push_back(1);
    putZigZag(p.level, p.sections - 1);
    p.level.push_back(0);
    putVarUInt(p.level, 0);
    putVarUInt(p.level, static_cast<std::uint32_t>(biomes.size()));
    p.level += biomes;
    p.level.push_back(0);
    // SubChunk: one answer for all sections of the chunk.
    putVarUInt(p.sub, kSubChunk);
    p.sub.push_back(0); // no cache
    putZigZag(p.sub, dimId);
    putLE32(p.sub, cx);
    putLE32(p.sub, minIndex);
    putLE32(p.sub, cz);
    putVarUInt(p.sub, static_cast<std::uint32_t>(p.sections));
    for (int i = 0; i < p.sections; ++i) {
        p.sub.push_back(0);
        p.sub.push_back(static_cast<char>(i));
        p.sub.push_back(0);
        if (empty[i]) {
            p.sub.push_back(6); // SuccessAllAir
            p.sub.push_back(0);
        } else {
            p.sub.push_back(1); // Success
            p.sub.push_back(1);
            putVarUInt(p.sub, static_cast<std::uint32_t>(data[i].size()));
            p.sub += data[i];
        }
        p.sub.push_back(0); // height map: no data
        p.sub.push_back(0);
        p.sub.push_back(0); // render height map: no data
        p.sub.push_back(0);
        p.sub.push_back(0); // no blob
    }
    return p;
}

} // namespace beous
