#pragma once

#include <algorithm>

namespace beous {

// A virtual camera's chunk windows, in chunks from its own chunk: it sends the rectangle (hx, hz half sides) and
// loads the rectangle and the margins around it (west, east, north, south: a grid camera's sides that face another
// camera can have a smaller margin, see config "innerMargin").
struct Window {
    int hx = 0, hz = 0;
    int mx0 = 0, mx1 = 0, mz0 = 0, mz1 = 0;
    [[nodiscard]] int half() const { return std::max(hx, hz); }
    // The farthest its loading window reaches from its own chunk.
    [[nodiscard]] int reach() const { return std::max({hx + mx0, hx + mx1, hz + mz0, hz + mz1}); }
    [[nodiscard]] bool operator==(Window const&) const = default;
};

// Chunks x0..x1, z0..z1.
struct ChunkBox {
    int x0, z0, x1, z1;
};

} // namespace beous
