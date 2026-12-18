// Beous: records what BDS sends to a player as a BREC1 recording, inside the server.
//
// - Every packet BDS sends passes NetworkSystem::_sendInternal with its serialized bytes (packet header + body), and
//   that is what is recorded.
// - A recording has to start at the start of a connection (StartGame, resource packs). The name is not known that
//   early, so while a name is armed every new connection is buffered from its first packet (NetworkSettings or the
//   handshake) until the player is created (PlayerConnectEvent). The armed player's buffer becomes the start of the
//   file; anyone else's buffer is thrown away.
// - Terrain must arrive as full chunks, not blob-cache hashes: while a name is armed, ClientCacheStatus from new
//   connections is read as "no cache".
// - The player's own movement input (PlayerAuthInput) is saved as the "upstream" EVENT.
// - Leaving the server ends the recording (connection_end, END).
// - Terrain fill: a real client asks only for the sections it draws, so a free replay camera would see holes. Three
//   seconds after a chunk is advertised, the sections nobody asked for are requested from BDS on the player's behalf;
//   the answers go into the recording only and are not sent to the client.

#include "mod/BeousMod.h"

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ll/api/event/EventBus.h"
#include "ll/api/event/player/PlayerConnectEvent.h"
#include "ll/api/event/server/ServerStoppingEvent.h"
#include "ll/api/event/world/ServerLevelTickEvent.h"
#include "ll/api/mod/RegisterHelper.h"
#include "ll/api/service/Bedrock.h"
#include "mc/legacy/ActorRuntimeID.h"
#include "mc/network/BatchedNetworkPeer.h"
#include "mc/network/NetworkConnection.h"
#include "mc/network/NetworkSystem.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/Level.h"

#include "mod/Hooks.h"

namespace beous {

void BeousMod::onTick() {
    struct Timed {
        Meter&            meter;
        Clock::time_point start = Clock::now();
        ~Timed() { meter.add(Clock::now() - start); }
    } timed{mOwnTicks};
    ++mTicks;
    {
        auto now  = Clock::now();
        mTickTime = mLastTick == Clock::time_point{} ? Clock::duration{} : now - mLastTick;
        mLastTick = now;
        if (mTickTime.count()) mServerTicks.add(mTickTime);
    }
    if (!mSaving.empty()) finishSaves();
    startPendingCams();
    tickCams();
    runCarry();
    if (mTicks % 20 == 0) {
        tickSessions();
        tickSchedules();
        tickStorage();
    }
    if (mLiveAreas.load() > 0 && mTicks % 4 == 0) syncActors(Clock::now()); // 5 times a second
    if (mTicks % 5 != 0) return; // 4 times a second
    auto now = Clock::now();
    if (mLiveAreas.load() > 0 && mTicks % 20 == 0) {
        std::unordered_map<std::uint64_t, int> dims;
        if (auto level = ll::service::getLevel())
            level->forEachPlayer([&](Player& p) {
                dims[p.getNetworkIdentifier().getHash()] = p.getDimensionId().mValue;
                return true;
            });
        std::lock_guard lock(mMutex);
        mConnDim.swap(dims);
        if (mTicks % 200 == 0)
            for (auto& [k, c] : mConns) std::erase_if(c.seen, [&](auto const& e) { return now - e.second > std::chrono::seconds(5); });
    }
    if (mTicks % 200 == 0) { // a grid's or cam's dedupe hashes (used only for 2 seconds); without rotation a part runs for days
        std::lock_guard lock(mMutex);
        for (auto& [k, g] : mGroups) std::erase_if(g->seen, [&](auto const& e) { return now - e.second > std::chrono::seconds(5); });
    }
    std::vector<std::pair<std::string, std::vector<FillRequest>>> work;
    {
        std::lock_guard lock(mMutex);
        for (auto& [k, c] : mConns) {
            if (!c.recording) continue;
            auto due = c.fill.due(now);
            if (!due.empty()) work.emplace_back(c.player, std::move(due));
        }
    }
    {
        // Requests the connection never picked up (it should within a tick): give up on them, with one warning.
        std::lock_guard lock(mInjectMutex);
        for (auto it = mInject.begin(); it != mInject.end();) {
            if (!it->second.packets.empty() && now - it->second.queuedAt > std::chrono::seconds(10)) {
                mInjectCount -= static_cast<int>(it->second.packets.size());
                if (!mWarnedInject.exchange(true))
                    getSelf().getLogger().warn(
                        "Terrain fill: the request was not accepted (dropping {})",
                        it->second.packets.size()
                    );
                it = mInject.erase(it);
            } else ++it;
        }
    }
    if (work.empty()) return;
    auto level   = ll::service::getLevel();
    auto network = ll::service::getNetworkSystem();
    if (!level || !network) return;
    for (auto& [name, requests] : work) {
        auto* player = level->getPlayer(name);
        if (!player) continue;
        // The connection's own batching layer: the one whose receive the hook below sees.
        auto* connection = network->getConnectionFromId(player->getNetworkIdentifier());
        if (!connection) continue;
        auto batched = connection->mBatchedPeer.lock();
        if (!batched) continue;
        void const* peer = batched.get();
        std::vector<std::string> raws;
        for (auto& r : requests)
            if (auto raw = encodeChecked(r)) raws.push_back(std::move(*raw));
        if (raws.empty()) continue;
        // Handed to the player's own connection as if the client had sent it (see the receive hook): BDS handles it
        // exactly like the client's own requests. The answer is kept from the client in onSend.
        std::lock_guard lock(mInjectMutex);
        auto& q = mInject[peer];
        if (q.packets.empty()) q.queuedAt = now;
        for (auto& raw : raws) q.packets.push_back(std::move(raw));
        mInjectCount += static_cast<int>(raws.size());
    }
}

bool BeousMod::enable() {
    readConfig();
    loadSessions();
    static bool hooked = false; // the hooks stay for the life of the process (see disable)
    if (!hooked) {
        installHooks();
        hooked = true;
    }
    auto& bus = ll::event::EventBus::getInstance();
    mConnect  = bus.emplaceListener<ll::event::PlayerConnectEvent>([this](ll::event::PlayerConnectEvent& e) {
        if (hasCams()) placeBeforeJoin(e.self());
        if (active()) onConnect(e.networkIdentifier(), e.self().getRealName(), e.self().getRuntimeID().rawID);
    });
    mTick     = bus.emplaceListener<ll::event::ServerLevelTickEvent>([this](ll::event::ServerLevelTickEvent&) {
        onTick(); // also with nothing recorded: sessions are restored and parts rotated here
    });
    mStopping = bus.emplaceListener<ll::event::ServerStoppingEvent>([this](ll::event::ServerStoppingEvent&) {
        mRecovery.stop();
        stopStorage();
        stopAll({});
    });
    registerCommand();
    if (mRecover) mRecovery.start(mDir, static_cast<std::uint64_t>(mMinFreeMiB) << 20, [this](bool problem, std::string const& m) {
        if (problem) getSelf().getLogger().warn("{}", m);
        else getSelf().getLogger().info("{}", m);
    });
    getSelf().getLogger().info("Running as server {}. Recordings go to: {}", mServer, utf8(mDir));
    return true;
}

bool BeousMod::disable() {
    mRecovery.stop();
    stopStorage();
    stopAll({}); // after this every hook sees active() == false and passes straight through
    // Like TpsMspt and InvLink: only drop the listeners. Removing them from the EventBus (or unhooking) while the
    // server stops destroyed the tick event's hook during a tick and crashed BDS (2026-11-14).
    mConnect.reset();
    mStopping.reset();
    mTick.reset();
    return true;
}

} // namespace beous

LL_REGISTER_MOD(beous::BeousMod, beous::BeousMod::getInstance());
