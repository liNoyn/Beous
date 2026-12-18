// The cameras as players: logging in, being placed, leaving.

#include "mod/BeousMod.h"

#include <algorithm>
#include <mutex>
#include <utility>

#include "ll/api/service/Bedrock.h"
#include "mc/legacy/ActorRuntimeID.h"
#include "mc/server/ServerPlayer.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/GameType.h"
#include "mc/world/level/Level.h"

namespace beous {

void BeousMod::startPendingCams() {
    if (mPendingCount.load() == 0 || mTicks % kStartEvery != 0 || mTickTime >= kSlowTick) return;
    std::lock_guard lock(mCamMutex);
    if (mPendingCams.empty()) return;
    auto p = std::move(mPendingCams.front());
    mPendingCams.pop_front();
    mPendingCount = static_cast<int>(mPendingCams.size());
    if (!p.client->start()) {
        getSelf().getLogger().error("{}: BDS did not accept camera {}", p.session, p.client->name());
        return;
    }
    mCams.push_back({p.client, p.x, p.y, p.z, p.dim, false, p.win, std::move(p.loaderTiles)});
    mCamCount = static_cast<int>(mCams.size());
    rebuildCamIndex();
}

void BeousMod::tickCams() {
    if (!hasCams()) return;
    std::lock_guard camLock(mCamMutex);
    auto level = ll::service::getLevel();
    if (!level) return;
    // Index for the send hook: when a camera came, went or got its runtime id.
    {
        auto index = camIndex();
        bool same  = index->own.size() == mCams.size();
        for (auto& c : mCams) {
            auto it = index->own.find(c.client->hash());
            same    = same && it != index->own.end() && it->second.first == c.client->runtimeId();
        }
        if (!same) rebuildCamIndex();
    }
    int budget = mTickTime < kSlowTick ? kLoadersPerTick : 0;
    for (auto& c : mCams) {
        if (c.client->closed() && (c.views[0] || c.views[1])) { // its player (and windows) are going away
            c.views[0] = c.views[1] = nullptr;
            c.loaders.clear();
            c.loaderTiles.clear();
            rebuildSquareViews();
        }
        if (!c.client->spawned() || c.client->closed()) continue;
        auto* player = level->getPlayer(c.client->name());
        if (!player || player->getRuntimeID().rawID != c.client->runtimeId()) continue;
        auto& p = *player;
        registerSquareViews(p, c);
        if (c.placed && mTicks % 20 == 0) dropStaleQueue(p, c.x, c.z, c.win);
        if (c.placed && !c.loadersPlanned) planLoaders(c);
        if (c.placed) openLoaders(p, c, budget);
        // The view distance grows by kRadiusStep a second: a large camera's whole window at once (20,000 chunks for
        // 129x129) held the server for most of a second (TPS 15, 2026-11-24).
        if (c.placed && c.asked < c.client->chunkRadius && mTicks % 20 == 0 && mTickTime < kSlowTick) {
            c.asked = std::min(c.client->chunkRadius, c.asked + kRadiusStep);
            c.client->requestRadius(c.asked);
        }
        if (!c.placed) {
            player->setPlayerGameType(GameType::Spectator);
            player->teleport(Vec3{c.x, c.y, c.z}, DimensionType{c.dim}, Vec2{0, 0});
            c.placed = true;
            c.asked = std::min(c.client->chunkRadius, kRadiusStep); // only now: see VirtualClient::kJoinRadius
            c.client->requestRadius(c.asked);
            getSelf().getLogger().info("Camera {}: set to spectator and placed at ({}, {}, {})", c.client->name(), c.x, c.y, c.z);
        }
        auto const& pos = player->getPosition();
        c.client->sendInput(pos.x, pos.y, pos.z);
    }
}

// The player of a camera exists, its game start is not sent yet: put it where it will film, so that the recording
// (and the replay) starts there. Until 2026-12-17 every recording began at the world spawn, with the chunks there, and
// the viewer had to teleport to what was recorded.
void BeousMod::placeBeforeJoin(ServerPlayer& player) {
    std::lock_guard lock(mCamMutex);
    for (auto& c : mCams) {
        if (c.client->hash() != player.getNetworkIdentifier().getHash()) continue;
        if (player.getDimensionId().mValue == c.dim) player.moveTo(Vec3{c.x, c.y, c.z}, Vec2{0, 0});
        return;
    }
}

} // namespace beous
