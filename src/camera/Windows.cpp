// The cameras' chunk windows: exactly the square they film, loaded by small views.

#include "mod/BeousMod.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>

#include "ll/api/service/Bedrock.h"
#include "mc/server/NetworkChunkPublisher.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/chunk/ChunkSourceViewGenerateMode.h"
#include "mc/world/level/chunk/ChunkViewSource.h"
#include "mc/world/level/chunk/LevelChunk.h"
#include "mc/world/level/dimension/Dimension.h"

namespace beous {

void BeousMod::registerSquareViews(Player& player, Cam& cam) {
    std::shared_ptr<ChunkViewSource> const&       own       = player.mChunkSource;
    std::shared_ptr<NetworkChunkPublisher> const& publisher = player.mChunkPublisherView;
    ChunkViewSource*                              sent      = nullptr;
    if (publisher) {
        std::shared_ptr<ChunkViewSource> const& s = publisher->mSource;
        sent                                      = s.get();
    }
    // The window's own flag (GridArea::mCircle) as well: the move argument alone did not change what was sent.
    if (own) own->mArea->mCircle = false;
    if (sent) sent->mArea->mCircle = false;
    if (cam.views[0] == own.get() && cam.views[1] == sent) return;
    bool first   = !cam.views[0] && !cam.views[1];
    cam.views[0] = own.get(), cam.views[1] = sent;
    rebuildSquareViews();
    if (first)
        getSelf().getLogger().info(
            "Camera {}: chunk window is now a rectangle ({}×{} chunks)",
            player.getRealName(),
            2 * cam.win.hx + 1,
            2 * cam.win.hz + 1
        );
}

void BeousMod::rebuildSquareViews() {
    std::lock_guard lock(mViewMutex);
    mSquareViews.clear();
    for (auto& c : mCams)
        for (auto* v : c.views)
            if (v) mSquareViews[v] = c.win;
}

Window BeousMod::squareView(void const* view) {
    std::lock_guard lock(mViewMutex);
    auto            it = mSquareViews.find(view);
    return it == mSquareViews.end() ? Window{} : it->second;
}

// A camera joins at the world spawn and is moved to its place on its first tick. The chunks BDS queued for it at
// the spawn stay in its chunk publisher's queue for good (they are outside its window now, so never sent) and are
// tried again every tick: 31 chunks, 620 failed attempts a second per camera (2026-11-20). Once everything queued is
// outside the camera's square, the queue is emptied. Never while a chunk it needs is waiting.
void BeousMod::dropStaleQueue(Player& player, double x, double z, Window const& win) {
    auto const& publisher = player.mChunkPublisherView;
    if (!publisher || win.hx <= 0) return;
    // BDS's hash for the key is not in the headers; clear() and iteration never hash, so any empty hasher fits.
    struct NoHash {
        size_t operator()(ChunkPositionAndDimension const&) const { return 0; }
    };
    auto& queue = reinterpret_cast<std::unordered_map<ChunkPositionAndDimension, std::weak_ptr<LevelChunk>, NoHash>&>(
        publisher.get()->mQueuedChunks
    );
    if (queue.empty()) return;
    // Where the camera was put (its reported position can still be the spawn for a moment after the move).
    int cx = static_cast<int>(std::floor(x)) >> 4, cz = static_cast<int>(std::floor(z)) >> 4;
    for (auto const& [where, chunk] : queue) {
        auto const& p = where.mPos.get();
        if (std::abs(p.x - cx) <= win.hx + 1 && std::abs(p.z - cz) <= win.hz + 1) return; // one it may still need
    }
    getSelf().getLogger().debug("Camera {}: removed {} chunks that could not be sent from the queue", player.getRealName(), queue.size());
    queue.clear();
}

// The small square views that load a camera's share, nearest the camera first.
void BeousMod::planLoaders(Cam& cam) {
    cam.loadersPlanned = true;
    int  cx = static_cast<int>(std::floor(cam.x)) >> 4, cz = static_cast<int>(std::floor(cam.z)) >> 4;
    auto away = [&](ChunkBox const& t) {
        int mx = t.x0 + t.x1 - 2 * cx, mz = t.z0 + t.z1 - 2 * cz;
        return mx * mx + mz * mz;
    };
    std::stable_sort(cam.loaderTiles.begin(), cam.loaderTiles.end(), [&](auto const& a, auto const& b) {
        return away(a) < away(b);
    });
}

void BeousMod::openLoaders(Player& player, Cam& cam, int& budget) {
    if (cam.loaderTiles.empty() || budget <= 0) return;
    auto level = ll::service::getLevel();
    auto dim   = level ? level->getDimension(cam.dim).lock() : nullptr;
    if (!dim) return;
    auto& main = *dim->mChunkSource;
    while (!cam.loaderTiles.empty() && budget > 0) {
        auto t = cam.loaderTiles.front();
        cam.loaderTiles.pop_front();
        --budget;
        auto view = player.$_createChunkSource(main);
        if (!view) continue;
        view->move(
            BlockPos{t.x0 * 16, 0, t.z0 * 16},
            BlockPos{t.x1 * 16 + 15, 0, t.z1 * 16 + 15},
            false,
            // GenerateAll: the corners beyond the camera's own (round) window may never have been generated,
            // and GenerateTickingAndSavedOnly does not generate them there (2026-11-21: 2,178 chunks missing).
            ChunkSourceViewGenerateMode::GenerateAll,
            [](gsl::span<std::shared_ptr<LevelChunk>>) {},
            nullptr
        );
        cam.loaders.push_back(std::move(view));
    }
    if (cam.loaderTiles.empty())
        getSelf().getLogger().info("Camera {}: loading with {} small views", player.getRealName(), cam.loaders.size());
}

} // namespace beous
