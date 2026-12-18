#pragma once

// A virtual camera player: a Bedrock client that lives inside BDS. BDS gets a connection
// (VirtualPeer) and treats it as a real player: it logs in, spawns, asks for chunks, and from then on BDS sends it
// everything a player there would see. Beous records that connection like any other.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

#include "camera/VirtualPeer.h"

class NetworkIdentifier;

namespace beous {

class VirtualClient : public std::enable_shared_from_this<VirtualClient> {
public:
    VirtualClient(std::string name, int protocol, std::function<void(std::string const&)> log);

    // Hands the connection to BDS and starts the login. False when BDS refuses the connection.
    bool start();

    [[nodiscard]] std::string const& name() const { return mName; }
    [[nodiscard]] std::uint64_t      hash() const { return mHash; }
    [[nodiscard]] std::uint64_t      runtimeId() const { return mRuntimeId.load(); }
    [[nodiscard]] bool               spawned() const { return mSpawned.load(); }
    [[nodiscard]] bool               closed() const { return mClosed.load(); }

    // Every tick once placed: the player input a real client sends (standing still), so the recording has the
    // local player's movement input the converter expects.
    void sendInput(float x, float y, float z);

    // Asks BDS for this view distance. At the start only kJoinRadius is asked: the camera joins at the world spawn
    // and is moved on its first tick; a camera's full view distance there sent thousands of spawn chunks into the
    // recording (13,000 at view distance 64, 2026-11-21). Beous asks for chunkRadius once the camera is in place.
    void requestRadius(int radius);
    static constexpr int kJoinRadius = 4;
    // Every camera logs in with this DeviceId (and a name starting with "Cam_", no XUID), so that other mods can
    // tell a Beous camera from a player.
    static constexpr char const* kDeviceId = "be0a5ca3e7a0c1d2b3e4f5a6b7c8d9e0";

    int              chunkRadius = 8;
    std::atomic<int> grantedRadius{0}, askedRadius{0};
    std::atomic<std::uint64_t> packets{0}, bytes{0}, levelChunks{0}, subChunks{0};

private:
    void onServerPacket(std::string const& data);
    void send(std::string const& packet);
    std::string login();

    std::string                             mName;
    int                                     mProtocol;
    std::function<void(std::string const&)> mLog;
    std::shared_ptr<VirtualPeer>            mPeer;
    std::uint64_t                           mHash = 0;
    std::atomic<std::uint64_t>              mRuntimeId{0};
    std::atomic<bool>                       mSpawned{false}, mClosed{false}, mCacheSent{false};
    std::string                             mUuid;
    std::uint64_t                           mTick = 0;
};

} // namespace beous
