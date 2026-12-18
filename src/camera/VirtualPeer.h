#pragma once

// A connection that exists only inside BDS: what BDS sends goes to a callback, what we queue is "received".
// Used for virtual camera players.

#include <chrono>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

#include "mc/network/Compressibility.h"
#include "mc/network/NetworkPeer.h"

namespace beous {

class VirtualPeer : public NetworkPeer {
public:
    std::function<void(std::string const&)> onSend; // raw bytes BDS sends to this connection
    bool                                    local = true;

    void push(std::string data) {
        std::lock_guard lock(mMutex);
        mInbox.push_back(std::move(data));
    }

    void sendPacket(std::string const& data, NetworkPeer::Reliability, Compressibility) override {
        if (onSend) onSend(data);
    }

    NetworkPeer::NetworkStatus getNetworkStatus() const override {
        alignas(NetworkPeer::NetworkStatus) static unsigned char zero[sizeof(NetworkPeer::NetworkStatus)] = {};
        return *reinterpret_cast<NetworkPeer::NetworkStatus const*>(zero);
    }

    bool isLocal() const override { return local; }
    bool isEncrypted() const override { return false; }

    NetworkPeer::DataStatus _receivePacket(
        std::string&                                                  outData,
        std::shared_ptr<std::chrono::steady_clock::time_point> const& timepointPtr
    ) override {
        std::lock_guard lock(mMutex);
        if (mInbox.empty()) return NetworkPeer::DataStatus::NoData;
        outData = std::move(mInbox.front());
        mInbox.pop_front();
        if (timepointPtr) *timepointPtr = std::chrono::steady_clock::now();
        return NetworkPeer::DataStatus::HasData;
    }

private:
    std::mutex              mMutex;
    std::deque<std::string> mInbox;
};

} // namespace beous
