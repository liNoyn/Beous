#pragma once

#include <string>

#include "mc/world/level/chunk/LevelChunk.h"
#include "mc/world/level/dimension/Dimension.h"

namespace beous {

// ------------------------------------------------------------------ terrain written from the world (carried-over parts)

// A chunk as BDS sends it to a client: LevelChunk (request mode: biomes only) and one SubChunk answer with every
// section up to the highest one that is not all air. Byte for byte what BDS sends (checked 2026-11-14 against
// recorded packets), except the height maps, which are left out ("no data").
struct ChunkPackets {
    std::string level;
    std::string sub;
    int         sections = 0;
};

ChunkPackets buildChunkPackets(Dimension& dim, int dimId, LevelChunk& lc, int cx, int cz);

} // namespace beous
