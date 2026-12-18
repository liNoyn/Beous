#include "mod/BeousMod.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <utility>

#include "ll/api/memory/Hook.h"
#include "mc/legacy/ActorRuntimeID.h"
#include "mc/network/BatchedNetworkPeer.h"
#include "mc/network/NetworkIdentifier.h"
#include "mc/network/NetworkPeer.h"
#include "mc/network/NetworkSystem.h"
#include "mc/network/Packet.h"
#include "mc/network/ServerNetworkHandler.h"
#include "mc/network/packet/PlayerAuthInputPacket.h"
#include "mc/server/ServerPlayer.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/chunk/ChunkSourceViewGenerateMode.h"
#include "mc/world/level/chunk/ChunkViewSource.h"
#include "mc/world/level/chunk/LevelChunk.h"
#include "mc/world/level/dimension/Dimension.h"

#include "mod/Hooks.h"

// ------------------------------------------------------------------ hooks

LL_TYPE_INSTANCE_HOOK(
    BeousSendHook,
    ll::memory::HookPriority::Normal,
    NetworkSystem,
    &NetworkSystem::_sendInternal,
    void,
    NetworkIdentifier const& id,
    Packet const&            packet,
    std::string const&       data
) {
    auto& mod = beous::BeousMod::getInstance();
    if (!mod.hasCams() && !mod.active()) {
        origin(id, packet, data);
        return;
    }
    auto        start = std::chrono::steady_clock::now();
    std::string replacement;
    int         hide = mod.hasCams() ? mod.hideCameras(id.getHash(), packet, data, replacement) : 0;
    auto const& out  = hide == 2 ? replacement : data;
    // 1: about a virtual camera, to a real player: never sent. An answer to our own terrain request is recorded only:
    // the client never asked for it.
    bool send = hide != 1 && !(mod.active() && mod.onSend(id, packet, out));
    mod.mSendNanos += static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count()
    );
    ++mod.mSendCount;
    if (send) origin(id, packet, out);
}

LL_TYPE_INSTANCE_HOOK(
    BeousReceiveHook,
    ll::memory::HookPriority::Normal,
    BatchedNetworkPeer,
    &BatchedNetworkPeer::$_receivePacket,
    NetworkPeer::DataStatus,
    std::string&                                                outData,
    std::shared_ptr<std::chrono::steady_clock::time_point> const& timepointPtr
) {
    auto  status = origin(outData, timepointPtr);
    auto& mod    = beous::BeousMod::getInstance();
    if (status == NetworkPeer::DataStatus::HasData) mod.onReceiveRaw(outData);
    // Nothing more from the client: hand over our terrain requests for this connection, as if the client sent them.
    else if (status == NetworkPeer::DataStatus::NoData && mod.hasInjected() && mod.takeInjected(this, outData))
        status = NetworkPeer::DataStatus::HasData;
    return status;
}

LL_TYPE_INSTANCE_HOOK(
    BeousAuthInputHook,
    ll::memory::HookPriority::Normal,
    ServerNetworkHandler,
    static_cast<void (ServerNetworkHandler::*)(NetworkIdentifier const&, PlayerAuthInputPacket const&)>(
        &ServerNetworkHandler::$handle
    ),
    void,
    NetworkIdentifier const&     source,
    PlayerAuthInputPacket const& packet
) {
    auto& mod = beous::BeousMod::getInstance();
    if (mod.active()) mod.onAuthInput(source, packet);
    origin(source, packet);
}

LL_TYPE_INSTANCE_HOOK(
    BeousEntityBroadcastHook,
    ll::memory::HookPriority::Normal,
    Dimension,
    &Dimension::$sendPacketForEntity,
    void,
    Actor const&  actor,
    Packet const& packet,
    Player const* except
) {
    auto& mod = beous::BeousMod::getInstance();
    if (mod.liveAreas()) {
        auto const& p = actor.getPosition();
        mod.onBroadcast(
            this->mId->mValue,
            static_cast<int>(std::floor(p.x)),
            static_cast<int>(std::floor(p.z)),
            actor.getRuntimeID().rawID,
            packet
        );
    }
    origin(actor, packet, except);
}

LL_TYPE_INSTANCE_HOOK(
    BeousPositionBroadcastHook,
    ll::memory::HookPriority::Normal,
    Dimension,
    &Dimension::$sendPacketForPosition,
    void,
    BlockPos const& position,
    Packet const&   packet,
    Player const*   except
) {
    auto& mod = beous::BeousMod::getInstance();
    if (mod.liveAreas()) mod.onBroadcast(this->mId->mValue, position.x, position.z, 0, packet);
    origin(position, packet, except);
}

// The cameras are not people: leave them out of max-players and the server-list count.
LL_TYPE_INSTANCE_HOOK(
    BeousPlayerCountHook,
    ll::memory::HookPriority::Normal,
    ServerNetworkHandler,
    &ServerNetworkHandler::_getActiveAndInProgressPlayerCount,
    int,
    mce::UUID excludePlayer
) {
    int count = origin(excludePlayer);
    int cams  = beous::BeousMod::getInstance().cameraCount();
    return count > cams ? count - cams : 0;
}

// Only the cameras see further than the server's view-distance: a grid no longer needs view-distance raised for
// everyone. A camera's requested radius (what its square needs) becomes its own limit, up to kMaxGrantedRadius.
LL_TYPE_INSTANCE_HOOK(
    BeousCameraRadiusHook,
    ll::memory::HookPriority::Normal,
    ServerPlayer,
    &ServerPlayer::setClientChunkRadius,
    void,
    uint  requestedRadius,
    uchar clientMaxChunkRadius
) {
    constexpr uint kLimit = beous::BeousMod::kMaxGrantedRadius;
    auto& mod = beous::BeousMod::getInstance();
    if (mod.hasCams() && requestedRadius > this->mMaxChunkRadius) {
        // Only Beous's own camera connections. Until 2026-12-13 a name starting with "Cam_" and no XUID was enough,
        // which any player could have on a server that does not check XUIDs (offline mode, some proxies).
        if (mod.isCameraConnection(this->getNetworkIdentifier().getHash()))
            this->mMaxChunkRadius = std::min(requestedRadius, kLimit);
    }
    origin(requestedRadius, clientMaxChunkRadius);
}

// A camera's chunk windows are cut to its square (as on Java) instead of Bedrock's circle: see
// BeousMod::cameraRadius and mSquareViews (rectangles for a grid's cells). Never grows a window.
LL_TYPE_INSTANCE_HOOK(
    BeousSquareViewHook,
    ll::memory::HookPriority::Normal,
    ChunkViewSource,
    static_cast<void (ChunkViewSource::*)(
        BlockPos const&,
        BlockPos const&,
        bool,
        ChunkSourceViewGenerateMode,
        std::function<void(gsl::span<std::shared_ptr<LevelChunk>>)>,
        float const*
    )>(&ChunkViewSource::move),
    void,
    BlockPos const&                                             blockMin,
    BlockPos const&                                             blockMax,
    bool                                                        isCircle,
    ChunkSourceViewGenerateMode                                 mode,
    std::function<void(gsl::span<std::shared_ptr<LevelChunk>>)> add,
    float const*                                                serverBuildRatio
) {
    auto&         mod = beous::BeousMod::getInstance();
    beous::Window w   = mod.hasCams() ? mod.squareView(this) : beous::Window{};
    if (w.hx <= 0) {
        origin(blockMin, blockMax, isCircle, mode, std::move(add), serverBuildRatio);
        return;
    }
    // The publisher's window (what is sent: only chunks already loaded): the rectangle. The loading window: the
    // rectangle and the margins around it, so that its border chunks get finished.
    bool     sent = mode == ChunkSourceViewGenerateMode::DontGenerateOnlyGet;
    BlockPos lo = blockMin, hi = blockMax;
    int      cx = ((blockMin.x + blockMax.x) / 2) >> 4, cz = ((blockMin.z + blockMax.z) / 2) >> 4;
    lo.x = std::max(lo.x, (cx - w.hx - (sent ? 0 : w.mx0)) * 16), hi.x = std::min(hi.x, (cx + w.hx + (sent ? 0 : w.mx1)) * 16 + 15);
    lo.z = std::max(lo.z, (cz - w.hz - (sent ? 0 : w.mz0)) * 16), hi.z = std::min(hi.z, (cz + w.hz + (sent ? 0 : w.mz1)) * 16 + 15);
    origin(lo, hi, false, mode, std::move(add), serverBuildRatio);
}

LL_TYPE_INSTANCE_HOOK(
    BeousDisconnectHook,
    ll::memory::HookPriority::Normal,
    ServerNetworkHandler,
    &ServerNetworkHandler::$onDisconnect,
    void,
    NetworkIdentifier const&               id,
    Connection::DisconnectFailReason const discoReason,
    Connection::DisconnectionStage const   disconnectStage,
    std::string const&                     messageFromServer,
    std::string const&                     messageBodyOverride,
    bool                                   skipMessage,
    std::string const&                     telemetryOverride
) {
    auto& mod = beous::BeousMod::getInstance();
    if (mod.active()) mod.onDisconnect(id);
    origin(id, discoReason, disconnectStage, messageFromServer, messageBodyOverride, skipMessage, telemetryOverride);
}

namespace beous {

void installHooks() {
    BeousSendHook::hook();
    BeousReceiveHook::hook();
    BeousAuthInputHook::hook();
    BeousDisconnectHook::hook();
    BeousEntityBroadcastHook::hook();
    BeousPositionBroadcastHook::hook();
    BeousPlayerCountHook::hook();
    BeousCameraRadiusHook::hook();
    BeousSquareViewHook::hook();
}

} // namespace beous
