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

#include <algorithm>
#include <climits>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <variant>
#include <memory>
#include <cmath>
#include <cstring>
#include <optional>
#include <random>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "ll/api/command/CommandHandle.h"
#include "ll/api/command/CommandRegistrar.h"
#include "ll/api/event/EventBus.h"
#include "ll/api/event/ListenerBase.h"
#include "ll/api/event/player/PlayerConnectEvent.h"
#include "ll/api/event/server/ServerStoppingEvent.h"
#include "ll/api/event/world/ServerLevelTickEvent.h"
#include "ll/api/service/Bedrock.h"
#include "ll/api/memory/Hook.h"
#include "ll/api/mod/NativeMod.h"
#include "ll/api/mod/RegisterHelper.h"
#include "mc/deps/core/utility/BinaryStream.h"
#include "mc/deps/core/utility/ReadOnlyBinaryStream.h"
#include "mc/network/BatchedNetworkPeer.h"
#include "mc/network/MinecraftPacketIds.h"
#include "mc/network/MinecraftPackets.h"
#include "mc/network/NetworkConnection.h"
#include "mc/network/NetworkIdentifier.h"
#include "mc/network/NetworkPeer.h"
#include "mc/network/NetworkSystem.h"
#include "mc/deps/certificates/WebKey.h"
#include "mod/VirtualClient.h"
#include "mc/world/level/GameType.h"
#include "mod/VirtualPeer.h"
#include "mc/network/Packet.h"
#include "mc/network/ServerNetworkHandler.h"
#include "mc/network/packet/PlayerAuthInputPacket.h"
#include "mc/network/packet/PlayerListPacket.h"
#include "mc/server/NetworkChunkPublisher.h"
#include "mc/server/ServerPlayer.h"
#include "mc/world/level/chunk/ChunkViewSource.h"
#include "mc/network/packet/SubChunkPacket.h"
#include "mc/network/packet/SubChunkRequestPacket.h"
#include "mc/util/VarIntDataOutput.h"
#include "mc/world/level/ChunkPos.h"
#include "mc/world/level/Level.h"
#include "mc/legacy/ActorRuntimeID.h"
#include "mc/legacy/ActorUniqueID.h"
#include "mc/world/level/SubChunkPos.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/item/SaveContextFactory.h"
#include "mc/deps/core/string/HashedString.h"
#include "mc/world/level/chunk/ChunkSource.h"
#include "mc/world/level/chunk/ChunkSourceViewGenerateMode.h"
#include "mc/world/level/chunk/ChunkViewSource.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/chunk/LevelChunk.h"
#include "mc/world/level/chunk/SubChunk.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/server/ServerPlayer.h"
#include "mc/server/commands/CommandOrigin.h"
#include "mc/server/commands/CommandOutput.h"
#include "mc/server/commands/CommandPermissionLevel.h"
#include "mc/world/actor/player/Player.h"

namespace beous {

using Clock = std::chrono::steady_clock;

namespace {

constexpr std::size_t kMaxPending   = 128u << 20; // bytes buffered for one connection before the name is known
// Config maxQueueMiB / maxFileMiB, 0: no limit (the default; how much memory and disk a recording may take is left
// to whoever installs Beous).
std::atomic<std::uint64_t> gMaxQueueBytes{0}; // bytes waiting for the writer thread
std::atomic<std::uint64_t> gMaxFileBytes{0};
constexpr auto        kPendingLimit = std::chrono::seconds(90);

constexpr int kNetworkSettings        = 143;
constexpr int kServerToClientHandshake = 3;
constexpr int kClientCacheStatus      = 129;
constexpr int kRequestNetworkSettings = 193;
constexpr int kLevelChunk             = 58;
constexpr int kSubChunk               = 174;
constexpr int kSubChunkRequest        = 175;

bool readVarUInt(std::string_view data, std::uint32_t& value, std::size_t& size) {
    value = 0;
    for (std::size_t i = 0; i < data.size() && i < 5; ++i) {
        auto b = static_cast<std::uint8_t>(data[i]);
        value |= static_cast<std::uint32_t>(b & 0x7f) << (7 * i);
        if (!(b & 0x80)) {
            size = i + 1;
            return true;
        }
    }
    return false;
}

int packetId(std::string_view data) {
    std::uint32_t v;
    std::size_t   n;
    return readVarUInt(data, v, n) ? static_cast<int>(v & 1023) : -1;
}

void putVarUInt(std::string& out, std::uint32_t v) {
    while (v > 0x7f) {
        out.push_back(static_cast<char>((v & 0x7f) | 0x80));
        v >>= 7;
    }
    out.push_back(static_cast<char>(v));
}

void putBE32(std::string& out, std::uint32_t v) {
    out.push_back(static_cast<char>(v >> 24));
    out.push_back(static_cast<char>(v >> 16));
    out.push_back(static_cast<char>(v >> 8));
    out.push_back(static_cast<char>(v));
}

std::string base64(std::string_view in) {
    static constexpr char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string           out;
    out.reserve((in.size() + 2) / 3 * 4);
    std::size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        std::uint32_t v = (std::uint8_t(in[i]) << 16) | (std::uint8_t(in[i + 1]) << 8) | std::uint8_t(in[i + 2]);
        out += {t[v >> 18], t[(v >> 12) & 63], t[(v >> 6) & 63], t[v & 63]};
    }
    if (i + 1 == in.size()) {
        std::uint32_t v = std::uint8_t(in[i]) << 16;
        out += {t[v >> 18], t[(v >> 12) & 63], '=', '='};
    } else if (i + 2 == in.size()) {
        std::uint32_t v = (std::uint8_t(in[i]) << 16) | (std::uint8_t(in[i + 1]) << 8);
        out += {t[v >> 18], t[(v >> 12) & 63], t[(v >> 6) & 63], '='};
    }
    return out;
}

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string stamp(char const* format) {
    auto    now = std::time(nullptr);
    std::tm tm{};
    gmtime_s(&tm, &now);
    char buf[64];
    std::strftime(buf, sizeof(buf), format, &tm);
    return buf;
}

} // namespace

// ------------------------------------------------------------------ one .brec file, written by its own thread

class Recording {
public:
    Recording(std::filesystem::path path, std::string const& header, std::string player, Clock::time_point origin)
    : mPath(std::move(path)),
      mPlayer(std::move(player)),
      mOrigin(origin) {
        mOut.open(mPath, std::ios::binary | std::ios::trunc);
        if (!mOut) throw std::runtime_error("cannot open " + mPath.string());
        std::string head = "BREC1\n";
        putBE32(head, static_cast<std::uint32_t>(header.size()));
        head += header;
        mOut.write(head.data(), static_cast<std::streamsize>(head.size()));
        mOut.flush(); // a live converter may open the file at once
        mWritten = head.size();
        mThread  = std::thread([this] { run(); });
    }
    ~Recording() { finish({}); }

    void packet(Clock::time_point at, std::string_view data) { push(1, at, data); }
    void event(Clock::time_point at, nlohmann::json const& e) { push(2, at, e.dump()); }

    // Writes END (with "stop" when reason is not empty) after everything queued, and closes the file.
    void finish(std::string const& reason) {
        {
            std::lock_guard lock(mMutex);
            if (mClosing) return;
            mClosing = true;
            if (mStop.empty()) mStop = reason;
        }
        mCv.notify_all();
        if (mThread.joinable()) mThread.join();
    }

    [[nodiscard]] std::string const&           player() const { return mPlayer; }
    std::string                                connectionId; // the BREC connection marker this file started with
    // Stopped by a limit (size, queue, write error): the session starts a new part.
    [[nodiscard]] bool stopped() {
        std::lock_guard lock(mMutex);
        return !mStop.empty() || mEnded;
    }
    [[nodiscard]] std::filesystem::path const& path() const { return mPath; }
    [[nodiscard]] std::uint64_t                written() const { return mWritten.load(); }
    // The size at which this file stops (0: config maxFileMiB; both 0: never). A large camera's parts get more
    // (Group::limitBytes).
    std::atomic<std::uint64_t>                 maxBytes{0};
    [[nodiscard]] std::uint64_t                limit() const {
        auto own = maxBytes.load();
        return own ? own : gMaxFileBytes.load();
    }
    [[nodiscard]] std::uint64_t                elapsedMs() const {
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - mOrigin).count()
        );
    }

private:
    void push(std::uint8_t type, Clock::time_point at, std::string_view data) {
        std::lock_guard lock(mMutex);
        if (mClosing) return;
        auto maxQueue = gMaxQueueBytes.load();
        if (!mStop.empty() || (maxQueue && mQueued + data.size() + 9 > maxQueue)) {
            if (mStop.empty()) mStop = "queue-full"; // the recording ends here (END carries the reason)
            mCv.notify_all();
            return;
        }
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(at - mOrigin).count();
        // No record time may go backwards ("gapOrder": "sequence-v1"); packets and input come from different threads.
        auto t = std::max(static_cast<std::uint32_t>(std::clamp<long long>(ms, 0, 0xffffffffLL)), mLastMs);
        mLastMs = t;
        std::string rec;
        rec.reserve(data.size() + 9);
        rec.push_back(static_cast<char>(type));
        putBE32(rec, t);
        putBE32(rec, static_cast<std::uint32_t>(data.size()));
        rec.append(data);
        mQueued += rec.size();
        mQueue.push_back(std::move(rec));
        mCv.notify_all();
    }

    void run() {
        std::unique_lock lock(mMutex);
        // Flushed at least once a second ("live": "tail-v1"): a live converter follows the file as it grows.
        auto lastFlush = Clock::now();
        bool dirty     = false;
        auto flush     = [&] {
            lock.unlock();
            mOut.flush();
            lock.lock();
            dirty     = false;
            lastFlush = Clock::now();
        };
        for (;;) {
            mCv.wait_for(lock, std::chrono::seconds(1), [this] { return !mQueue.empty() || mClosing || !mStop.empty(); });
            if (!mStop.empty() && !mEnded) break; // stopped by a limit: END now, drop the rest
            if (mQueue.empty()) {
                if (mClosing) break;
                if (dirty) flush(); // idle: hand over what was written
                continue;
            }
            if (dirty && Clock::now() - lastFlush >= std::chrono::seconds(1)) flush(); // busy: once a second
            dirty = true;
            auto rec = std::move(mQueue.front());
            mQueue.pop_front();
            mQueued -= rec.size();
            lock.unlock();
            mOut.write(rec.data(), static_cast<std::streamsize>(rec.size()));
            mWritten += rec.size();
            bool failed = !mOut;
            lock.lock();
            ++mOffered; // only PACKET and EVENT are queued
            if (failed) mStop = "write-failed";
            else if (limit() && mWritten.load() > limit()) mStop = "size-limit";
        }
        mQueue.clear();
        mQueued = 0;
        nlohmann::json end{{"offered", mOffered}, {"dropped", mDropped}};
        if (!mStop.empty()) end["stop"] = mStop;
        auto        body = end.dump();
        std::string rec;
        rec.push_back(4);
        putBE32(rec, mLastMs);
        putBE32(rec, static_cast<std::uint32_t>(body.size()));
        rec += body;
        mEnded = true;
        lock.unlock();
        mOut.write(rec.data(), static_cast<std::streamsize>(rec.size()));
        mOut.close();
        // A stop by a limit leaves the thread here; finish() still joins it.
        lock.lock();
        mCv.wait(lock, [this] { return mClosing; });
    }

    std::filesystem::path      mPath;
    std::string                mPlayer;
    Clock::time_point          mOrigin;
    std::ofstream              mOut;
    std::thread                mThread;
    std::mutex                 mMutex;
    std::condition_variable    mCv;
    std::deque<std::string>    mQueue;
    std::size_t                mQueued       = 0;
    std::uint64_t              mOffered      = 0;
    std::uint64_t              mDropped      = 0; // nothing is skipped silently: a limit ends the recording instead
    std::uint32_t              mLastMs       = 0;
    std::atomic<std::uint64_t> mWritten{0};
    std::string                mStop;
    bool                       mClosing = false;
    bool                       mEnded   = false;
};

// ------------------------------------------------------------------ terrain fill

struct FillRequest {
    int              dimension, x, y, z;
    std::vector<int> sections; // y offsets from the chunk's lowest section
};

// Tracks the sections of advertised chunks (LevelChunk in request mode) that have no answer yet. Not thread safe:
// used under BeousMod::mMutex.
class TerrainFill {
public:
    static constexpr std::size_t kMaxChunks   = 4096;
    static constexpr int         kMaxInFlight = 96;
    static constexpr auto        kDelay       = std::chrono::seconds(3);

    std::uint64_t requestedSections = 0, withheldResponses = 0;
    std::unordered_set<std::uint64_t> advertised; // every chunk BDS sent to this connection
    [[nodiscard]] bool wasAdvertised(int dim, int x, int z) const { return advertised.contains(key(dim, x, z)); }
    bool          ignoreClientAnswers = false; // test only ("fillTest"): fill even what the client asked for

    // A new LevelChunk starts a new generation of that chunk: earlier answers no longer count.
    void level(std::string_view data, Clock::time_point now) {
        std::size_t i = 0;
        auto        uv = [&](std::uint32_t& out) {
            std::size_t n;
            if (i > data.size() || !readVarUInt(data.substr(i), out, n)) return false;
            i += n;
            return true;
        };
        auto sv = [&](int& out) {
            std::uint32_t u;
            if (!uv(u)) return false;
            out = static_cast<int>((u >> 1) ^ (0u - (u & 1)));
            return true;
        };
        std::uint32_t header, sections;
        int           x, z, dim, limit = -1;
        if (!uv(header) || !sv(x) || !sv(z) || !sv(dim) || !uv(sections) || i >= data.size()) return;
        bool request = data[i++] != 0;
        auto k       = key(dim, x, z);
        advertised.insert(k);
        mChunks.erase(k);
        if (!request || !sv(limit)) return;
        int lo, end;
        if (!range(dim, lo, end)) return;
        int count = end - lo;
        if (limit >= 0) count = std::min(count, limit + 1);
        if (count <= 0) return;
        while (mChunks.size() >= kMaxChunks && !mOrder.empty()) {
            auto [old, at] = mOrder.front();
            mOrder.pop_front();
            auto it = mChunks.find(old);
            if (it != mChunks.end() && it->second.at == at) mChunks.erase(it);
        }
        mChunks[k] = Chunk{now, lo, count >= 32 ? 0xffffffffu : (1u << count) - 1, false};
        mOrder.emplace_back(k, now);
    }

    // true when this answers a request made here: it belongs to the recording only.
    bool response(SubChunkPacket const& p) {
        int         dim    = p.mDimensionType->mValue;
        auto const& center = p.mCenterPos.get();
        std::string sig    = signatureHead(dim, center.x, center.y, center.z);
        for (auto const& e : *p.mSubChunkData) {
            sig.push_back(static_cast<char>(e.mSubChunkPosOffset->mX));
            sig.push_back(static_cast<char>(e.mSubChunkPosOffset->mY));
            sig.push_back(static_cast<char>(e.mSubChunkPosOffset->mZ));
        }
        auto o    = mOutstanding.find(sig);
        bool ours = o != mOutstanding.end();
        if (ours) {
            mInFlight -= o->second;
            mOutstanding.erase(o);
            ++withheldResponses;
        }
        using R = SubChunkPacketPayload::SubChunkRequestResult;
        for (auto const& e : *p.mSubChunkData) {
            auto const& data     = e.mSerializedSubChunk.get();
            bool        answered = e.mResult == R::SuccessAllAir || (e.mResult == R::Success && data && !data->empty());
            // A failed answer to our own request is final for this generation (no retry loop).
            if ((!answered || ignoreClientAnswers) && !ours) continue;
            int px = center.x + e.mSubChunkPosOffset->mX;
            int py = center.y + e.mSubChunkPosOffset->mY;
            int pz = center.z + e.mSubChunkPosOffset->mZ;
            auto it = mChunks.find(key(dim, px, pz));
            if (it == mChunks.end()) continue;
            int index = py - it->second.minimum;
            if (index >= 0 && index < 32) it->second.missing &= ~(1u << index);
        }
        return ours;
    }

    // Chunks advertised at least kDelay ago that still miss sections, within the in-flight bound.
    std::vector<FillRequest> due(Clock::time_point now) {
        std::vector<FillRequest> out;
        for (std::size_t i = 0; i < mOrder.size() && mInFlight < kMaxInFlight;) {
            auto [k, at] = mOrder[i];
            auto it      = mChunks.find(k);
            bool stale   = it == mChunks.end() || it->second.at != at;
            if (!stale && it->second.missing == 0) {
                mChunks.erase(it);
                stale = true;
            }
            if (stale) {
                if (i == 0) mOrder.pop_front();
                else ++i;
                continue;
            }
            if (now - at < kDelay) break; // advertisement order
            auto& c = it->second;
            ++i;
            if (c.requested) continue;
            c.requested = true;
            auto        pos = unkey(k);
            FillRequest r{pos[0], pos[1], c.minimum, pos[2], {}};
            std::string sig = signatureHead(r.dimension, r.x, r.y, r.z);
            for (int b = 0; b < 32; ++b)
                if (c.missing & (1u << b)) {
                    r.sections.push_back(b);
                    sig.push_back(0);
                    sig.push_back(static_cast<char>(b));
                    sig.push_back(0);
                }
            if (mOutstanding.contains(sig)) continue;
            mOutstanding[sig] = static_cast<int>(r.sections.size());
            mInFlight += static_cast<int>(r.sections.size());
            requestedSections += r.sections.size();
            out.push_back(std::move(r));
        }
        return out;
    }

private:
    struct Chunk {
        Clock::time_point at;
        int               minimum;
        std::uint32_t     missing;
        bool              requested;
    };

    static std::uint64_t key(int dim, int x, int z) {
        return (static_cast<std::uint64_t>(static_cast<std::uint8_t>(dim)) << 56)
             | (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x) & 0x0fffffffu) << 28)
             | (static_cast<std::uint32_t>(z) & 0x0fffffffu);
    }
    static std::array<int, 3> unkey(std::uint64_t k) {
        auto sign28 = [](std::uint32_t v) { return static_cast<int>(v << 4) >> 4; };
        return {
            static_cast<int>(static_cast<std::int8_t>(k >> 56)),
            sign28(static_cast<std::uint32_t>((k >> 28) & 0x0fffffffu)),
            sign28(static_cast<std::uint32_t>(k & 0x0fffffffu))
        };
    }
    // Section ranges as a converter checks them.
    static bool range(int dim, int& lo, int& end) {
        switch (dim) {
        case 0: lo = -4; end = 20; return true;
        case 1: lo = 0; end = 8; return true;
        case 2: lo = 0; end = 16; return true;
        default: return false;
        }
    }
    static std::string signatureHead(int dim, int x, int y, int z) {
        return std::to_string(dim) + "," + std::to_string(x) + "," + std::to_string(y) + "," + std::to_string(z) + ":";
    }

    std::unordered_map<std::uint64_t, Chunk>                mChunks;
    std::deque<std::pair<std::uint64_t, Clock::time_point>> mOrder;
    std::unordered_map<std::string, int>                    mOutstanding;
    int                                                     mInFlight = 0;
};

// ------------------------------------------------------------------ terrain written from the world (wide area)

// A chunk as BDS sends it to a client: LevelChunk (request mode: biomes only) and one SubChunk answer with every
// section up to the highest one that is not all air. Byte for byte what BDS sends (checked 2026-11-14 against
// recorded packets), except the height maps, which are left out ("no data").
struct ChunkPackets {
    std::string level;
    std::string sub;
    int         sections = 0;
};

void putZigZag(std::string& out, int v) {
    putVarUInt(out, (static_cast<std::uint32_t>(v) << 1) ^ static_cast<std::uint32_t>(v >> 31));
}

void putLE32(std::string& out, std::int32_t v) {
    auto u = static_cast<std::uint32_t>(v);
    out.push_back(static_cast<char>(u));
    out.push_back(static_cast<char>(u >> 8));
    out.push_back(static_cast<char>(u >> 16));
    out.push_back(static_cast<char>(u >> 24));
}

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

// ------------------------------------------------------------------ connections and armed names

struct Pending {
    Clock::time_point                                     first;
    std::vector<std::pair<Clock::time_point, std::string>> packets;
    std::size_t                                           bytes = 0;
};

// /beous wide: chunks around a point, written from the world into the recording only (not sent to the client), so
// the recorded area is a square of any size instead of the server's round view distance.
// The area is loaded 8×8 chunks at a time through a chunk view (the way BDS loads chunks around a player), so a
// large area never holds more than one tile in memory.
struct WideTile {
    int                              x0, z0, x1, z1; // chunk bounds, inclusive
    std::vector<std::pair<int, int>> chunks;         // in the area and not already sent by BDS
};

struct WideJob {
    int                              dimId = 0, cx = 0, cz = 0, radius = 0;
    std::deque<WideTile>             tiles; // nearest first
    std::shared_ptr<ChunkViewSource> view;  // the tile being loaded
    // The last tiles' views stay open a little longer: a chunk on the border between two tiles only gets decorated
    // while both sides are loaded; closing the previous view first left every other border chunk half generated.
    std::deque<std::shared_ptr<ChunkViewSource>> previous;
    std::vector<std::pair<int, int>> pending;
    Clock::time_point                tileStarted;
    std::uint64_t                    written = 0, skipped = 0;
    Clock::time_point                started;
};

struct Reader8 {
    std::string_view d;
    std::size_t      i  = 0;
    bool             ok = true;
    std::uint64_t    uv() {
        std::uint64_t v = 0;
        for (int sh = 0; sh < 70; sh += 7) {
            if (i >= d.size()) {
                ok = false;
                return 0;
            }
            auto b = static_cast<std::uint8_t>(d[i++]);
            v |= static_cast<std::uint64_t>(b & 0x7f) << sh;
            if (!(b & 0x80)) return v;
        }
        ok = false;
        return 0;
    }
    std::int64_t sv() {
        auto u = uv();
        return static_cast<std::int64_t>((u >> 1) ^ (0 - (u & 1)));
    }
    std::uint8_t byte() {
        if (i >= d.size()) {
            ok = false;
            return 0;
        }
        return static_cast<std::uint8_t>(d[i++]);
    }
    std::uint32_t le32() {
        std::uint32_t v = 0;
        for (int k = 0; k < 4; ++k) v |= static_cast<std::uint32_t>(byte()) << (8 * k);
        return v;
    }
};


// The live area of /beous area (chunk bounds, inclusive): block changes and players in it go into the recording.
struct AreaBounds {
    int dimId, cx0, cz0, cx1, cz1;
    [[nodiscard]] bool containsChunk(int dim, int cx, int cz) const {
        return dim == dimId && cx >= cx0 && cx <= cx1 && cz >= cz0 && cz <= cz1;
    }
    [[nodiscard]] bool containsBlock(int dim, int x, int z) const { return containsChunk(dim, x >> 4, z >> 4); }
};

constexpr int kMaxAreaChunks = 128;

struct Group {
    std::string                                                               name;
    std::shared_ptr<Recording>                                                rec;
    std::uint64_t                                                             primary = 0;
    std::unordered_map<std::uint64_t, std::unordered_set<std::uint64_t>>      present; // actor rid -> cameras that have it
    std::unordered_map<std::uint64_t, std::uint64_t>                          chunkOwner; // chunk -> camera that recorded it
    std::unordered_map<std::size_t, Clock::time_point>                        seen;
    std::vector<std::string>                                                  cams;
    std::optional<AreaBounds>                                                 area; // the grid's area
    std::string                                                               title;
    int                                                                       part = 1;
    int                                                                       joined = 0; // cameras that joined (under mMutex)
    bool                                                                      lost = false; // split: a camera cannot come back (under mMutex)
    // Further cameras that left, to be started again into this same recording (under mMutex): their names, and the
    // connection each left from (what it had in the recording is handed to the camera that comes back).
    std::vector<std::string>                                                  rejoin;
    std::unordered_map<std::string, std::uint64_t>                            lostKey; // lower(camera) -> connection
    bool                                                                      warnedMissing = false;
    bool                                                                      coverageChecked = false;
    // For the live converter (header "archiveRadius"): the farthest chunk any camera can receive from any chunk
    // publisher centre, as a converter measures it. -1: unknown.
    int                                                                       archiveRadius = -1;
    // Carrying a session over to its next part without the cameras logging in again (BeousMod::carryOver): what the
    // primary camera received up to its spawn, the last packet of each kind that sets the player's state, and the
    // player list. Under mMutex.
    std::vector<std::pair<Clock::time_point, std::string>>                    startPackets;
    std::size_t                                                               startBytes = 0;
    bool                                                                      startDone  = false;
    std::map<int, std::string>                                                lastState;
    std::vector<std::string>                                                  playerList;
    std::uint64_t                                                             limitBytes = 0; // 0: config maxFileMiB
};

bool isAreaPacket(int pid);
bool actorPacketRuntimeId(int pid, std::string_view data, std::uint64_t& rid);
bool addedRuntimeId(int pid, std::string_view data, std::uint64_t& rid);
bool addPlayerRuntimeId(std::string_view data, std::uint64_t& rid);
bool removeActorUniqueId(std::string_view data, std::int64_t& uid);
std::string removeActorBytes(std::int64_t uniqueId);
bool areaPacketXZ(int pid, std::string_view data, int& x, int& z);

struct Conn {
    std::shared_ptr<Group>     group;     // /beous grid: the shared recording this camera feeds
    std::optional<AreaBounds>  area;
    std::unordered_map<std::size_t, Clock::time_point> seen; // area packets already in this recording (dedupe)
    std::unordered_set<std::uint64_t> bdsShown; // runtime ids of players BDS itself added for this connection
    struct Tracked {
        std::int64_t uid;
        Vec3         pos;
        Vec2         rot;
        bool         ground;
    };
    std::unordered_map<std::uint64_t, Tracked> ours; // actors this recording added itself (live area)
    std::unordered_set<std::uint64_t> areaActors;    // actors in the area now (refreshed by syncActors)
    std::unordered_set<std::uint64_t> unshowable;    // actors without an add packet (never shown to clients)
    std::uint64_t                     cameraRid = 0; // the recorded player itself
    std::unique_ptr<WideJob>   wide;
    std::unique_ptr<Pending>   pending;   // before the player is known
    std::shared_ptr<Recording> recording; // the armed player's connection
    std::string                player;    // known once recording
    TerrainFill                fill;      // from the first packet on (chunks arrive before the player is known)
};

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

class BeousMod {
public:
    // The largest half side of one /beous cam (129x129 chunks).
    static constexpr int kMaxBigHalf = 64;
    // The largest grid cell, in chunks.
    static constexpr int kMaxTile = 48;
    // The largest view distance BDS gives a camera (BeousCameraRadiusHook): cameraRadius(kMaxBigHalf) and room.
    static constexpr int kMaxGrantedRadius = 96;

    static BeousMod& getInstance() {
        static auto* instance = new BeousMod;
        return *instance;
    }
    BeousMod() : mSelf(*ll::mod::NativeMod::current()) {}
    [[nodiscard]] ll::mod::NativeMod& getSelf() const { return mSelf; }

    bool load() { return true; }
    bool enable();
    bool disable();

    // hooks
    // true: the packet answers our own terrain request; it is recorded and must not reach the client
    bool onSend(NetworkIdentifier const& id, Packet const& packet, std::string const& data);
    void onReceiveRaw(std::string& data);
    bool takeInjected(void const* peer, std::string& out);
    [[nodiscard]] bool hasInjected() const { return mInjectCount.load(std::memory_order_relaxed) > 0; }
    void onAuthInput(NetworkIdentifier const& id, Packet const& packet);
    void onDisconnect(NetworkIdentifier const& id);

    [[nodiscard]] bool active() const { return mActive.load(std::memory_order_relaxed); }
    [[nodiscard]] bool armed() const { return mArmedCount.load(std::memory_order_relaxed) > 0; }
    [[nodiscard]] bool liveAreas() const { return mLiveAreas.load(std::memory_order_relaxed) > 0; }
    // Dimension::sendPacketForEntity / sendPacketForPosition: BDS hands out a packet about something at (bx, bz)
    // to whoever can see it. Recorded here, before the recipients are chosen (nobody near, or the actor itself
    // excluded, still counts).
    void onBroadcast(int dimId, int bx, int bz, std::uint64_t actorRid, Packet const& packet);

private:
    void readConfig();
    void registerCommand();
    void onConnect(NetworkIdentifier const& id, std::string const& name, std::uint64_t rid);
    void updateActive(); // mMutex held
    std::shared_ptr<Recording> start(std::string const& name, Pending& pending, Group const* group = nullptr);
    void stopAll(std::string const& reason);
    void onTick();
    void runWide(Clock::time_point now);
    bool captureArea(std::uint64_t key, int pid, std::string const& data, Clock::time_point now);
    bool groupAccept(Conn& c, std::uint64_t key, int pid, std::string const& data, Clock::time_point now);
    void syncActors(Clock::time_point now);
    void captureActor(std::uint64_t key, std::uint64_t rid, std::string const& data, Clock::time_point now);

    ll::mod::NativeMod&                     mSelf;
    std::string                             mServer = "bds";
    bool                                    mFillTest = false;
    bool                                    mWideGenerate = false; // generate never-visited chunks for /beous wide
    bool                                    mEveryone = false; // config "everyoneCanUse": /beous for every player, not only OPs
    std::filesystem::path                   mDir;
    std::mutex                              mMutex;
    std::unordered_map<std::uint64_t, Conn> mConns;
    std::unordered_map<std::string, std::string> mArmed; // lower(name) -> name as typed
    std::atomic<bool>                       mActive{false};
    std::atomic<int>                        mArmedCount{0};
    std::atomic<int>                        mProtocol{0}; // from the last RequestNetworkSettings
    std::atomic<std::uint64_t>              mForcedCache{0};
    struct Cam {
        std::shared_ptr<VirtualClient> client;
        float                          x, y, z;
        int                            dim;
        bool                           placed;
        Window                         win; // the rectangle it must send, and its margins
        // The small square views it opens (see openLoaders), a few a tick, nearest first: its own rectangle and
        // margin, or its share of a grid's (the views nearest to it).
        std::deque<ChunkBox>                          loaderTiles; // still to open
        std::vector<std::shared_ptr<ChunkViewSource>> loaders;
        bool                                          loadersPlanned = false;
        int                                           asked = 0; // view distance asked for so far (see kRadiusStep)
        void const*                                   views[2] = {nullptr, nullptr}; // its windows, as registered
    };
    std::vector<Cam> mCams;
    void             tickCams();
    // Cameras waiting to log in: one every kStartEvery ticks. Sixteen logging in at once held the server for most
    // of a second (TPS 14, 2026-11-24).
    struct PendingCam {
        std::shared_ptr<VirtualClient> client;
        float                          x, y, z;
        int                            dim;
        Window                         win;
        std::deque<ChunkBox>           loaderTiles;
        std::shared_ptr<Group>         group;
        std::string                    session;
    };
    std::deque<PendingCam> mPendingCams; // under mCamMutex
    std::atomic<int>       mPendingCount{0};
    static constexpr int   kStartEvery = 5;
    void                   startPendingCams();

public:
    // Where a camera films, to start it again after it left (restartLost).
    struct CamSpot {
        float                 x, y, z;
        Window                win;
        std::vector<ChunkBox> loaderTiles;
        int                   radius;
        Clock::time_point     restarted{};
    };
    struct Session {
        std::string              name, kind, title; // kind: "grid" or "cam"
        int                      dim = 0;
        AreaBounds               area{0, 0, 0, 0, 0};
        int                      cellsX = 1, cellsZ = 1, radius = 8, part = 0; // grid: cameras across and down
        float                    x = 0, y = 150, z = 0;
        std::shared_ptr<Group>   group;
        Clock::time_point        partStarted;
        std::vector<std::string> files;
        std::map<std::string, CamSpot> spots; // lower(camera) -> where it films (this part)
    };

private:
    std::map<std::string, Session> mSessions; // main thread only, by lower(name)
    bool                           mRestored = false;
    // rotateMinutes, maxFileMiB, maxQueueMiB: 0 = none (the default): a session is one file from start to stop.
    int                            mRotateMinutes = 0, mMaxFileMiB = 0, mMaxQueueMiB = 0, mMinFreeMiB = 2048, mMaxCameras = 16;
    // Config "squareMargin": chunks loaded around a camera's square, so that the square's border chunks are finished
    // (decorated and lit). "radiusExtra": view distance a camera asks for beyond its square's half side.
    // "innerMargin": the margin on a grid camera's sides that face another camera (-1: squareMargin).
    int                            mMargin = 6, mRadiusExtra = 1, mInnerMargin = -1;
    std::string cameraName(Session const& s, int index) const;
    void        startCameras(Session& s);
    void        stopCameras(Session& s, std::string const& reason);
    bool        carryOver(Session& s);
    void        saveSessions();
    void        loadSessions();
    void        restoreSessions();
    std::vector<Session> mToRestore; // read from sessions.json at enable
    void        tickSessions();
    void        restartLost(Session& s);
    [[nodiscard]] int camerasInUse() const { return mCamCount.load() + mPendingCount.load(); }

    // How a camera gets exactly its square (Java's shape) instead of Bedrock's circle. A player has two windows: the
    // loading one (view distance + 6, GenerateTickingAndSavedOnly) and the publisher's (view distance, only chunks
    // already loaded), which is what gets sent. Both are cut by BeousSquareViewHook: the publisher's to the square,
    // the loading one to the square and mMargin around it. BDS only sends a chunk about 5 chunks inside the player's
    // own loading window (2026-11-24, a 17x17 camera: margin 2-3 sent 11x13, 4-5 sent 15x17, 6 all of it), so the
    // margin is 6. BDS still cuts the corners of a large loading window round (a circle of the box's half side + 6),
    // so a camera whose square and margin are wider than that also gets small square views (kLoaderTile wide, too
    // small to lose corners; openLoaders), which generate what was never generated. The camera asks for its
    // square's half side and mRadiusExtra only; until 2026-11-24 it asked for about 1.4 times the half side and its
    // loading window stayed a circle around the square's corners.
    [[nodiscard]] int cameraRadius(int half) const { return half + mRadiusExtra; }
    [[nodiscard]] static bool needsLoaders(Window const& w) { return w.reach() > 14; }
    static constexpr int kLoaderTile = 16;
    // Loader views opened per tick in all, and not while the server is behind (the last tick took longer than this).
    static constexpr int  kLoadersPerTick = 2;
    static constexpr int  kRadiusStep     = 8;
    static constexpr auto kSlowTick       = std::chrono::milliseconds(60);
    Clock::time_point     mLastTick{};
    Clock::duration       mTickTime{};
    void                  planLoaders(Cam& cam);
    void                  openLoaders(Player& player, Cam& cam, int& budget);

    // A new part that keeps the cameras: the next file starts with the primary camera's game start, its state, the
    // actors the recording shows and the terrain as it is now (written from the world over the next ticks).
    struct CarryJob {
        std::shared_ptr<Recording>       rec;
        std::string                      name;
        int                              dim = 0;
        std::vector<std::pair<int, int>> chunks;
        std::size_t                      next = 0;
        std::uint64_t                    written = 0, missing = 0;
        Clock::time_point                started;
        std::string                      spawn; // PlayStatus PlayerSpawn: after the chunks around the camera
        std::size_t                      spawnAfter = 0; // chunks (nearest first) written before the spawn
    };
    std::deque<CarryJob> mCarry;
    void                 noteGroupPacket(Group& g, int pid, std::string const& data, std::uint64_t cameraRid, Clock::time_point now);
    void                 runCarry();

    // /beous grid: the area cut into cellsX x cellsZ cells of equal size (they differ by one chunk at most), one camera
    // each. A camera sends its cell and one chunk around it (what stands on the border) as a rectangle. Until
    // 2026-11-24 cells were squares of one size from the area's corner: the last row and column could be a thin
    // strip filmed by a whole square camera.
    struct Cell {
        int    x0, z0, x1, z1, cx, cz; // the cell, and the camera's chunk
        Window win;
    };
    [[nodiscard]] std::vector<Cell> splitArea(AreaBounds const& a, int nx, int nz) const;
    // The cameras across and down for cells at most `side` chunks wide.
    [[nodiscard]] static std::pair<int, int> cellsFor(AreaBounds const& a, int side) {
        return {(a.cx1 - a.cx0 + side) / side, (a.cz1 - a.cz0 + side) / side};
    }
    // /beous grid without a cell size: the split that costs least, cells up to kMaxTile wide, maxCams cameras at
    // most. A camera costs what its own loading window holds and kCameraCost (a player and its connection); the
    // grid's area itself is loaded once whatever the split. {0, 0}: none fits.
    [[nodiscard]] std::pair<int, int> autoSplit(AreaBounds const& a, int maxCams) const;
    std::recursive_mutex mCamMutex; // mCams; also taken again by the send hook while a camera is being placed
    std::set<std::pair<std::uint64_t, std::uint64_t>> mCamUuids; // the cameras' player-list uuids
    std::unordered_set<std::uint64_t>  mCamRids;    // under mMutex: every virtual camera's runtime id
    std::unordered_set<std::string>    mCamNames;   // under mMutex: lower(name) of every virtual camera
    std::unordered_set<std::uint64_t>  mCamHashes;  // under mMutex: their connections
    std::unordered_map<std::string, std::shared_ptr<Group>> mGroups;     // under mMutex: by lower(name)
    std::unordered_map<std::string, std::shared_ptr<Group>> mGroupOfCam; // under mMutex: lower(camera) -> group
    std::atomic<int> mCamCount{0};

    // The cameras' chunk windows (Player::mChunkSource and its NetworkChunkPublisher's source), read by the
    // ChunkViewSource::move hook (value: the camera's window). Rebuilt from mCams whenever a
    // camera's windows change or a camera leaves, so a freed window's address never stays in it.
    mutable std::mutex                       mViewMutex;
    std::unordered_map<void const*, Window>  mSquareViews;
    void                                     registerSquareViews(Player& player, Cam& cam);
    void                                     rebuildSquareViews(); // mCamMutex held
    void                                     dropStaleQueue(Player& player, double x, double z, Window const& win);

    // What the send hook needs to hide the cameras, rebuilt when they change instead of for every packet.
    struct CamIndex {
        std::unordered_set<std::uint64_t>                                          rids;
        std::unordered_map<std::uint64_t, std::pair<std::uint64_t, std::string>> own; // connection -> rid, name
        std::vector<std::string>                                                   names;
        bool                              complete = true; // every camera's runtime id is known
    };
    std::mutex                      mIndexMutex;
    std::shared_ptr<CamIndex const> mIndex = std::make_shared<CamIndex>();
    std::shared_ptr<CamIndex const> camIndex();
    void                            rebuildCamIndex(); // mCamMutex held

public:
    // Not a camera's window: hx 0.
    [[nodiscard]] Window squareView(void const* view);
    [[nodiscard]] int  cameraCount() const { return mCamCount.load(std::memory_order_relaxed); }
    [[nodiscard]] bool hasCams() const { return mCamCount.load(std::memory_order_relaxed) > 0; }
    int hideCameras(std::uint64_t key, Packet const& packet, std::string const& data, std::string& replacement, bool ownRecording = false);

private:
    struct InjectQueue {
        std::deque<std::string> packets;
        Clock::time_point       queuedAt;
    };
    std::optional<std::string>              encodeChecked(FillRequest const& r);
    std::mutex                              mInjectMutex;
    std::unordered_map<void const*, InjectQueue> mInject; // peer -> raw packets to hand to BDS as received
    std::atomic<int>                        mInjectCount{0};
    std::atomic<int>                        mRequestEncoding{0};
    std::atomic<bool>                       mWarnedInject{false};
    ll::event::ListenerPtr                  mConnect, mStopping, mTick;
    std::uint64_t                           mTicks = 0;
    std::unordered_map<std::uint64_t, int>  mConnDim;      // connection -> dimension of its player (refreshed)
    std::atomic<int>                        mLiveAreas{0}; // recordings with a live area
    std::unordered_map<std::int64_t, std::uint64_t> mUniqueToRuntime; // players' unique id -> runtime id
    std::map<int, std::uint64_t>            mBroadcastCounts; // packet id -> recorded from broadcasts (diagnostics)
    std::uint64_t                           mOwnSkipped = 0;  // camera copies skipped as already recorded
    int                                     mConnectionSeq = 0;

    friend struct Commands;
};

void BeousMod::updateActive() {
    mArmedCount = static_cast<int>(mArmed.size());
    int live    = 0;
    for (auto& [k, c] : mConns) live += c.recording && c.area ? 1 : 0;
    mLiveAreas = live;
    mActive     = !mArmed.empty() || !mConns.empty();
}

bool BeousMod::onSend(NetworkIdentifier const& id, Packet const& packet, std::string const& data) {
    auto key = id.getHash();
    auto now = Clock::now();
    int  pid = packetId(data);
    std::shared_ptr<Recording> rec;
    bool                       withhold = false;
    bool skipOwn = mLiveAreas.load(std::memory_order_relaxed) > 0 && isAreaPacket(pid) && captureArea(key, pid, data, now);
    std::string preface; // written before this packet (a RemoveActor for an actor BDS now shows itself)
    std::string camData; // for a camera's own recording: the packet without the other cameras
    int         camHide = 0;
    if (hasCams()) {
        bool isCam;
        {
            std::lock_guard lock(mMutex);
            isCam = mCamHashes.contains(key);
        }
        if (isCam) camHide = hideCameras(key, packet, data, camData, true);
    }
    std::string const& recordData = camHide == 2 ? camData : data;
    if (mLiveAreas.load(std::memory_order_relaxed) > 0) {
        std::uint64_t rid;
        if (actorPacketRuntimeId(pid, data, rid)) captureActor(key, rid, data, now);
    }
    {
        std::lock_guard lock(mMutex);
        auto it = mConns.find(key);
        if (it == mConns.end()) {
            if (mArmed.empty()) return false;
            // Only a connection seen from its first packet can become a recording.
            if (pid != kNetworkSettings && pid != kServerToClientHandshake) return false;
            auto& c          = mConns[key];
            c.pending        = std::make_unique<Pending>();
            c.fill.ignoreClientAnswers = mFillTest;
            c.pending->first = now;
            updateActive();
            it = mConns.find(key);
        }
        auto& c = it->second;
        if ((pid == 12 || pid == 13 || pid == 15) && !c.group) { // BDS adds an actor: if we added it ourselves, take ours out first
            std::uint64_t rid;
            if (addedRuntimeId(pid, data, rid)) {
                if (auto o = c.ours.find(rid); o != c.ours.end()) {
                    preface = removeActorBytes(o->second.uid);
                    c.ours.erase(o);
                }
                c.bdsShown.insert(rid);
            }
        } else if (pid == 14) {
            std::int64_t uid;
            if (removeActorUniqueId(data, uid))
                if (auto r = mUniqueToRuntime.find(uid); r != mUniqueToRuntime.end()) c.bdsShown.erase(r->second);
        }
        if (pid == kLevelChunk) c.fill.level(data, now);
        else if (pid == kSubChunk && static_cast<int>(packet.getId()) == kSubChunk)
            withhold = c.fill.response(static_cast<SubChunkPacket const&>(packet));
        if (c.pending) {
            if (now - c.pending->first > kPendingLimit || c.pending->bytes + data.size() > kMaxPending) {
                mConns.erase(it); // never identified (or far too much before the player exists)
                updateActive();
                return false;
            }
            c.pending->bytes += data.size();
            c.pending->packets.emplace_back(now, data);
            return withhold;
        }
        rec = c.recording;
        if (rec && (camHide == 1 || (c.group && !groupAccept(c, key, pid, recordData, now)))) rec.reset();
        if (rec && c.group && key == c.group->primary) noteGroupPacket(*c.group, pid, recordData, c.cameraRid, now);
        if (rec && c.area && !skipOwn && !c.group && (isAreaPacket(pid) || !c.seen.empty())) {
            auto h = std::hash<std::string_view>{}(data);
            if (auto s = c.seen.find(h); s != c.seen.end() && now - s->second < std::chrono::seconds(2)) {
                skipOwn = true;
                ++mOwnSkipped;
            } else if (isAreaPacket(pid)) {
                c.seen[h] = now; // recorded below: another player's copy of the same change is not added again
            }
        }
    }
    if (rec && !preface.empty()) rec->packet(now, preface);
    if (rec && !skipOwn) rec->packet(now, recordData);
    return withhold;
}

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

// ------------------------------------------------------------------ live area: block changes (/beous area)

// Packets BDS sends about blocks, with where they happen. Sent to whoever is near; a copy goes into each recording
// whose live area contains the place, once (the same bytes go to several players). Positions carry no dimension:
// the receiving player's dimension decides.
bool isAreaPacket(int pid) {
    switch (pid) {
    case 21:  // UpdateBlock
    case 25:  // LevelEvent (block break particles, ...)
    case 26:  // BlockEvent (chest lid, ...)
    case 56:  // BlockActorData (signs, chests, ...)
    case 123: // LevelSoundEvent
    case 172: // UpdateSubChunkBlocks
        return true;
    default:
        return false;
    }
}

// x and z in blocks. Checked against recorded packets (2026-11-14): UpdateBlock parses to the end, the others start
// with the position.
bool areaPacketXZ(int pid, std::string_view data, int& x, int& z) {
    std::size_t   i = 0, n;
    std::uint32_t u;
    auto          uv = [&]() {
        if (i > data.size() || !readVarUInt(data.substr(i), u, n)) return false;
        i += n;
        return true;
    };
    auto sv = [&](int& out) {
        if (!uv()) return false;
        out = static_cast<int>((u >> 1) ^ (0u - (u & 1)));
        return true;
    };
    auto f32 = [&](int& out) {
        if (i + 4 > data.size()) return false;
        float f;
        std::memcpy(&f, data.data() + i, 4);
        i += 4;
        if (!std::isfinite(f)) return false;
        out = static_cast<int>(std::floor(f));
        return true;
    };
    if (!uv()) return false; // header
    int y;
    switch (pid) {
    case 21:
    case 26:
    case 56:
    case 172:
        return sv(x) && uv() && sv(z);
    case 25:
        return sv(y) && f32(x) && f32(y) && f32(z);
    case 123:
        return uv() && f32(x) && f32(y) && f32(z);
    default:
        return false;
    }
}

// Returns true when the sending connection is itself a recording that already has these bytes (from another
// player's copy): its normal recording path must skip them.
bool BeousMod::captureArea(std::uint64_t key, int pid, std::string const& data, Clock::time_point now) {
    int x, z;
    if (!areaPacketXZ(pid, data, x, z)) return false;
    bool skipOwn = false;
    auto hash = std::hash<std::string_view>{}(data);
    std::vector<std::shared_ptr<Recording>> targets;
    {
        std::lock_guard lock(mMutex);
        auto            d = mConnDim.find(key);
        if (d == mConnDim.end()) return false;
        for (auto& [k, c] : mConns) {
            if (!c.recording || !c.area || !c.area->containsBlock(d->second, x, z)) continue;
            auto& seen = c.group ? c.group->seen : c.seen;
            if (k == key) {
                // The connection's own copy is recorded (and marked as recorded) by the normal path. Marking it here
                // made that path take it for a copy already written and drop it: block changes that reach the
                // recording only this way (UpdateSubChunkBlocks: /fill, explosions, world eaters) were lost.
                if (auto it = seen.find(hash); it != seen.end() && now - it->second < std::chrono::seconds(2))
                    skipOwn = true; // another player's copy is in already
                continue;
            }
            auto [it, fresh] = seen.try_emplace(hash, now);
            if (!fresh && now - it->second < std::chrono::seconds(2)) continue; // already in this recording
            it->second = now;
            targets.push_back(c.recording); // another player's copy
        }
    }
    for (auto& rec : targets) rec->packet(now, data);
    return skipOwn;
}

// ------------------------------------------------------------------ live area: packets about actors

// BDS shows the camera only the players near it. Anyone else inside the area is added to the recording here:
// AddPlayer as BDS itself builds it (Actor::tryCreateAddActorPacket), then MovePlayer while they move, and
// RemoveActor when they leave the area or the server. If BDS starts showing such a player to the camera itself, ours
// is removed first so the replay never has the same player twice.

std::string movePlayerBytes(std::uint64_t runtimeId, Vec3 const& pos, Vec2 const& rot, bool onGround) {
    std::string out;
    putVarUInt(out, 19);
    auto putVarUInt64 = [&](std::uint64_t v) {
        while (v > 0x7f) {
            out.push_back(static_cast<char>((v & 0x7f) | 0x80));
            v >>= 7;
        }
        out.push_back(static_cast<char>(v));
    };
    auto putF32 = [&](float f) {
        char b[4];
        std::memcpy(b, &f, 4);
        out.append(b, 4);
    };
    putVarUInt64(runtimeId);
    putF32(pos.x);
    putF32(pos.y);
    putF32(pos.z);
    putF32(rot.x); // pitch
    putF32(rot.y); // yaw
    putF32(rot.y); // head yaw
    out.push_back(0); // mode: normal
    out.push_back(onGround ? 1 : 0);
    putVarUInt64(0); // not riding
    out.push_back(0); // no teleport data
    putVarUInt64(0); // tick
    return out;
}

std::string removeActorBytes(std::int64_t uniqueId) {
    std::string   out;
    std::uint64_t z = (static_cast<std::uint64_t>(uniqueId) << 1) ^ static_cast<std::uint64_t>(uniqueId >> 63);
    putVarUInt(out, 14);
    while (z > 0x7f) {
        out.push_back(static_cast<char>((z & 0x7f) | 0x80));
        z >>= 7;
    }
    out.push_back(static_cast<char>(z));
    return out;
}

// AddPlayer: uuid (16 bytes), name, then the runtime id.
bool addPlayerRuntimeId(std::string_view data, std::uint64_t& rid) {
    std::size_t   i = 0, n;
    std::uint32_t u;
    if (!readVarUInt(data, u, n)) return false;
    i = n + 16;
    if (i > data.size() || !readVarUInt(data.substr(i), u, n)) return false;
    i += n + u; // name
    rid = 0;
    for (int shift = 0; shift < 70 && i < data.size(); shift += 7) {
        auto b = static_cast<std::uint8_t>(data[i++]);
        rid |= static_cast<std::uint64_t>(b & 0x7f) << shift;
        if (!(b & 0x80)) return true;
    }
    return false;
}

// RemoveActor: the unique id.
bool removeActorUniqueId(std::string_view data, std::int64_t& uid) {
    std::size_t   i = 0, n;
    std::uint32_t u;
    if (!readVarUInt(data, u, n)) return false;
    i = n;
    std::uint64_t z = 0;
    for (int shift = 0; shift < 70 && i < data.size(); shift += 7) {
        auto b = static_cast<std::uint8_t>(data[i++]);
        z |= static_cast<std::uint64_t>(b & 0x7f) << shift;
        if (!(b & 0x80)) {
            uid = static_cast<std::int64_t>((z >> 1) ^ (0 - (z & 1)));
            return true;
        }
    }
    return false;
}

// ------------------------------------------------------------------ live area: everything that moves in it

// Every actor in the area (players, mobs, items, ...) is in the recording: either BDS shows it to the camera, or it
// is added here with the AddActor/AddPlayer that BDS itself builds (Actor::tryCreateAddActorPacket). What happens to
// them afterwards comes from BDS: broadcasts (onBroadcast) and what BDS sends about them to whoever is near
// (captureActor). Actors nobody is near do not move, so nothing is lost.

std::uint64_t readVarUInt64(std::string_view data, std::size_t& i, bool& ok) {
    std::uint64_t v = 0;
    for (int shift = 0; shift < 70 && i < data.size(); shift += 7) {
        auto b = static_cast<std::uint8_t>(data[i++]);
        v |= static_cast<std::uint64_t>(b & 0x7f) << shift;
        if (!(b & 0x80)) {
            ok = true;
            return v;
        }
    }
    ok = false;
    return 0;
}

// The runtime id an actor packet is about (the first field, after the action for Animate).
bool actorPacketRuntimeId(int pid, std::string_view data, std::uint64_t& rid) {
    switch (pid) {
    case 17:  // TakeItemActor (the item)
    case 18:  // MoveActorAbsolute
    case 27:  // ActorEvent
    case 29:  // UpdateAttributes
    case 31:  // MobEquipment
    case 32:  // MobArmorEquipment
    case 39:  // SetActorData
    case 40:  // SetActorMotion
    case 44:  // Animate
    case 111: // MoveActorDelta
        break;
    default:
        return false;
    }
    std::size_t   i = 0;
    bool          ok;
    readVarUInt64(data, i, ok); // header
    if (!ok) return false;
    if (pid == 44) {
        readVarUInt64(data, i, ok); // action
        if (!ok) return false;
    }
    rid = readVarUInt64(data, i, ok);
    return ok;
}

// AddActor / AddItemActor: unique id, then runtime id. AddPlayer: see addPlayerRuntimeId.
bool addedRuntimeId(int pid, std::string_view data, std::uint64_t& rid) {
    if (pid == 12) return addPlayerRuntimeId(data, rid);
    if (pid != 13 && pid != 15) return false;
    std::size_t i = 0;
    bool        ok;
    readVarUInt64(data, i, ok); // header
    if (!ok) return false;
    readVarUInt64(data, i, ok); // unique id
    if (!ok) return false;
    rid = readVarUInt64(data, i, ok);
    return ok;
}

void BeousMod::captureActor(std::uint64_t key, std::uint64_t rid, std::string const& data, Clock::time_point now) {
    auto                                    h = std::hash<std::string_view>{}(data);
    std::vector<std::shared_ptr<Recording>> targets;
    {
        std::lock_guard lock(mMutex);
        for (auto& [k, c] : mConns) {
            if (k == key || !c.recording || !c.area || !c.areaActors.contains(rid)) continue;
            if (mCamRids.contains(rid)) continue; // a virtual camera
            bool shown = c.group ? c.group->present.contains(rid) : (c.bdsShown.contains(rid) || c.ours.contains(rid));
            if (!shown) continue; // not added yet: the next sync adds it
            auto& seen       = c.group ? c.group->seen : c.seen;
            auto [it, fresh] = seen.try_emplace(h, now);
            if (!fresh && now - it->second < std::chrono::seconds(2)) continue;
            it->second = now;
            targets.push_back(c.recording);
        }
    }
    for (auto& rec : targets) rec->packet(now, data);
}

void BeousMod::syncActors(Clock::time_point now) {
    struct Seen {
        Actor*        actor;
        std::uint64_t rid;
        std::int64_t  uid;
        int           dim, bx, bz;
    };
    auto level = ll::service::getLevel();
    if (!level) return;
    std::vector<Seen>                               actors;
    std::unordered_map<std::int64_t, std::uint64_t> uids;
    for (Actor* a : level->getRuntimeActorList()) {
        if (!a) continue;
        auto const& p = a->getPosition();
        Seen        s{
            a,
            a->getRuntimeID().rawID,
            a->getOrCreateUniqueID().rawID,
            a->getDimensionId().mValue,
            static_cast<int>(std::floor(p.x)),
            static_cast<int>(std::floor(p.z))
        };
        uids[s.uid] = s.rid;
        actors.push_back(s);
    }
    std::vector<std::pair<std::shared_ptr<Recording>, std::string>>                 out;
    std::vector<std::tuple<std::uint64_t, std::shared_ptr<Recording>, Actor*, std::uint64_t>> adds;
    {
        std::lock_guard lock(mMutex);
        mUniqueToRuntime.swap(uids);
        for (auto& [k, c] : mConns) {
            if (!c.recording || !c.area) continue;
            std::unordered_set<std::uint64_t> inside;
            for (auto& s : actors) {
                if (s.rid == c.cameraRid || mCamRids.contains(s.rid) || !c.area->containsBlock(s.dim, s.bx, s.bz)) continue;
                inside.insert(s.rid);
                if (c.ours.contains(s.rid) || c.unshowable.contains(s.rid)) continue;
                if (c.group ? c.group->present.contains(s.rid) : c.bdsShown.contains(s.rid)) continue;
                c.ours[s.rid] = {s.uid};
                if (c.group) c.group->present[s.rid].insert(0);
                adds.emplace_back(k, c.recording, s.actor, s.rid);
            }
            for (auto it = c.ours.begin(); it != c.ours.end();) { // gone, or out of the area
                if (inside.contains(it->first)) {
                    ++it;
                    continue;
                }
                bool still = false; // a camera still shows it: only our part goes
                if (c.group)
                    if (auto pr = c.group->present.find(it->first); pr != c.group->present.end()) {
                        pr->second.erase(0);
                        still = !pr->second.empty();
                        if (!still) c.group->present.erase(pr);
                    }
                if (!still) out.emplace_back(c.recording, removeActorBytes(it->second.uid));
                it = c.ours.erase(it);
            }
            c.areaActors.swap(inside);
        }
    }
    std::vector<std::pair<std::uint64_t, std::uint64_t>> failed;
    for (auto& [k, rec, actor, rid] : adds) {
        auto packet = actor->tryCreateAddActorPacket();
        if (!packet) {
            failed.emplace_back(k, rid); // not something clients are shown
            continue;
        }
        std::string bytes;
        putVarUInt(bytes, static_cast<std::uint32_t>(packet->getId()) & 1023);
        BinaryStream stream(bytes);
        packet->write(stream);
        rec->packet(now, bytes);
    }
    if (!failed.empty()) {
        std::lock_guard lock(mMutex);
        for (auto& [k, rid] : failed)
            if (auto it = mConns.find(k); it != mConns.end()) {
                it->second.ours.erase(rid);
                it->second.unshowable.insert(rid);
                if (it->second.group)
                    if (auto pr = it->second.group->present.find(rid); pr != it->second.group->present.end()) {
                        pr->second.erase(0);
                        if (pr->second.empty()) it->second.group->present.erase(pr);
                    }
            }
    }
    for (auto& [rec, bytes] : out) rec->packet(now, bytes);
}

void BeousMod::onBroadcast(int dimId, int bx, int bz, std::uint64_t actorRid, Packet const& packet) {
    auto now = Clock::now();
    std::vector<std::shared_ptr<Recording>> targets;
    std::string                             bytes;
    {
        std::lock_guard lock(mMutex);
        for (auto& [k, c] : mConns)
            if (c.recording && c.area && c.area->containsBlock(dimId, bx, bz) && (!actorRid || actorRid != c.cameraRid)
                && !mCamRids.contains(actorRid))
                targets.push_back(c.recording);
        if (targets.empty()) return;
        putVarUInt(bytes, static_cast<std::uint32_t>(packet.getId()) & 1023);
        BinaryStream stream(bytes);
        packet.write(stream);
        auto h = std::hash<std::string_view>{}(bytes);
        targets.clear();
        for (auto& [k, c] : mConns) {
            if (!c.recording || !c.area || !c.area->containsBlock(dimId, bx, bz)) continue;
            if (actorRid && (actorRid == c.cameraRid || mCamRids.contains(actorRid))) continue;
            if (c.group && actorRid && !c.group->present.contains(actorRid)) continue; // not in the recording yet
            auto& seen       = c.group ? c.group->seen : c.seen;
            auto [it, fresh] = seen.try_emplace(h, now);
            if (!fresh && now - it->second < std::chrono::seconds(2)) continue;
            it->second = now;
            targets.push_back(c.recording);
        }
        if (!targets.empty()) ++mBroadcastCounts[static_cast<int>(packet.getId()) & 1023];
    }
    for (auto& rec : targets) rec->packet(now, bytes);
}

// ------------------------------------------------------------------ hiding the virtual cameras from real players

// What BDS sends to a real player about a virtual camera never leaves: its AddPlayer and everything about its actor,
// its row in the player list, the "joined"/"left" messages. The cameras' own connections are not touched.
// Returns: 0 send as is, 1 drop, 2 send `replacement` instead.
int BeousMod::hideCameras(std::uint64_t key, Packet const& packet, std::string const& data, std::string& replacement, bool ownRecording) {
    auto index = camIndex();
    if (index->names.empty()) return 0;
    // what a camera itself receives is never changed; its own recording hides the other cameras and keeps itself
    auto own = index->own.find(key);
    if (own != index->own.end() && !ownRecording) return 0;
    std::uint64_t     ownRid  = own != index->own.end() ? own->second.first : 0;
    std::string const none;
    std::string const& ownName = own != index->own.end() ? own->second.second : none;
    if (own != index->own.end() && index->names.size() == 1) return 0; // no other camera
    auto isCam = [&](std::uint64_t r) { return r != 0 && r != ownRid && index->rids.contains(r); };
    auto isCamName = [&](std::string const& n) {
        return n != ownName && std::find(index->names.begin(), index->names.end(), n) != index->names.end();
    };
    int           pid = packetId(data);
    std::uint64_t rid;
    switch (pid) {
    case 12: // AddPlayer
        return addPlayerRuntimeId(data, rid) && isCam(rid) ? 1 : 0;
    case 19: { // MovePlayer
        std::size_t i = 0;
        bool        ok;
        readVarUInt64(data, i, ok);
        rid = readVarUInt64(data, i, ok);
        return ok && isCam(rid) ? 1 : 0;
    }
    case 14: { // RemoveActor (unique id)
        std::int64_t uid;
        if (!removeActorUniqueId(data, uid)) return 0;
        std::lock_guard lock(mMutex);
        auto            r = mUniqueToRuntime.find(uid);
        return r != mUniqueToRuntime.end() && isCam(r->second) ? 1 : 0;
    }
    case 9: // Text: "<camera> joined / left the game"
        if (data.find("multiplayer.player.") == std::string::npos) return 0;
        for (auto& n : index->names)
            if (n != ownName && data.find(n) != std::string::npos) return 1;
        return 0;
    case 63: { // PlayerList: take the cameras' rows out
        if (static_cast<int>(packet.getId()) != 63) return 0;
        auto& list    = const_cast<PlayerListPacket&>(static_cast<PlayerListPacket const&>(packet));
        auto& entries = list.mEntries.get();
        bool  any     = false;
        for (auto& e : entries) {
            if (auto* add = std::get_if<PlayerListPacketPayload::AddEntry>(&e)) {
                if (isCamName(add->mName.get())) {
                    std::lock_guard lock(mCamMutex);
                    mCamUuids.insert({add->mUUID->a, add->mUUID->b});
                    any = true;
                }
            } else if (auto* rm = std::get_if<PlayerListPacketPayload::RemoveEntry>(&e)) {
                std::lock_guard lock(mCamMutex);
                if (mCamUuids.contains({rm->mUUID->a, rm->mUUID->b})) any = true;
            }
        }
        if (!any) return 0;
        // Copy the rows to keep (the entries' move-assignment is not exported, so no erase).
        std::vector<PlayerListPacketPayload::Entry> keep;
        for (auto const& e : entries) {
            bool camera;
            if (auto* add = std::get_if<PlayerListPacketPayload::AddEntry>(&e)) {
                camera = isCamName(add->mName.get());
            } else {
                auto&           rm = std::get<PlayerListPacketPayload::RemoveEntry>(e);
                std::lock_guard lock(mCamMutex);
                camera = mCamUuids.contains({rm.mUUID->a, rm.mUUID->b});
            }
            if (!camera) keep.push_back(e);
        }
        if (keep.empty()) return 1;
        auto saved = std::move(entries);
        entries    = std::move(keep);
        std::uint32_t header;
        std::size_t   n;
        readVarUInt(data, header, n);
        replacement = data.substr(0, n);
        BinaryStream stream(replacement);
        packet.write(stream);
        entries = std::move(saved);
        return 2;
    }
    default:
        if (actorPacketRuntimeId(pid, data, rid) && isCam(rid)) return 1;
        return 0;
    }
}

// Rebuilt by tickCams when the cameras change. Until every camera's runtime id is known (a camera that is still
// logging in), the send hook builds it again itself, so nothing about a joining camera slips through.
std::shared_ptr<BeousMod::CamIndex const> BeousMod::camIndex() {
    {
        std::lock_guard lock(mIndexMutex);
        if (mIndex->complete) return mIndex;
    }
    std::lock_guard lock(mCamMutex);
    rebuildCamIndex();
    std::lock_guard index(mIndexMutex);
    return mIndex;
}

void BeousMod::rebuildCamIndex() {
    auto next = std::make_shared<CamIndex>();
    for (auto& c : mCams) {
        auto r = c.client->runtimeId();
        if (r) next->rids.insert(r);
        else next->complete = false;
        next->own[c.client->hash()] = {r, c.client->name()};
        next->names.push_back(c.client->name());
    }
    std::lock_guard lock(mIndexMutex);
    mIndex = std::move(next);
}


// ------------------------------------------------------------------ several virtual cameras, one recording

// /beous grid: the area is split into tiles, one virtual camera each. Every camera is a real connection to BDS; the
// first one is the recording (game start, its own view), the others add the world they see: chunks, actors, block
// changes. Each actor is added once and removed only when no camera sees it any more; each chunk comes from one
// camera; packets two cameras both received are kept once; the cameras never see each other in the recording.
std::uint64_t groupChunkKey(int dim, int x, int z) {
    return (static_cast<std::uint64_t>(static_cast<std::uint8_t>(dim)) << 56)
         | (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x) & 0x0fffffffu) << 28)
         | (static_cast<std::uint32_t>(z) & 0x0fffffffu);
}

// World packets a secondary camera contributes. Everything else it receives (its own game start, inventory,
// player list, time, ...) the primary camera already has.
bool groupWorldPacket(int pid) {
    switch (pid) {
    case 12: case 13: case 14: case 15: case 17: case 18: case 19: case 21: case 22: case 25: case 26: case 27:
    case 29: case 31: case 32: case 39: case 40: case 41: case 44: case 56: case 58: case 111: case 123: case 165:
    case 172: case 174:
        return true;
    default:
        return false;
    }
}

// Under mMutex. True when `data` (sent to camera `key`) goes into the group's recording.
bool BeousMod::groupAccept(Conn& c, std::uint64_t key, int pid, std::string const& data, Clock::time_point now) {
    auto& g       = *c.group;
    bool  primary = key == g.primary;
    if (!primary && !groupWorldPacket(pid)) return false;
    std::uint64_t rid = 0;
    bool          hasRid = false;
    if (pid == 12 || pid == 13 || pid == 15) hasRid = addedRuntimeId(pid, data, rid);
    else if (pid == 19) {
        std::size_t i = 0;
        bool        ok;
        readVarUInt64(data, i, ok);
        rid    = readVarUInt64(data, i, ok);
        hasRid = ok;
    } else hasRid = actorPacketRuntimeId(pid, data, rid);
    if (pid == 14) {
        std::int64_t uid;
        if (!removeActorUniqueId(data, uid)) return primary;
        auto r = mUniqueToRuntime.find(uid);
        if (r == mUniqueToRuntime.end()) return primary;
        rid    = r->second;
        hasRid = true;
    }
    if (hasRid) {
        if (mCamRids.contains(rid) && rid != c.cameraRid) return false; // another camera: never in the recording
        if (rid == c.cameraRid) return primary;                          // a camera itself: only the recorded one
        if (pid == 12 || pid == 13 || pid == 15) {
            auto& who   = g.present[rid];
            bool  first = who.empty();
            who.insert(key);
            return first;
        }
        if (pid == 14) {
            auto it = g.present.find(rid);
            if (it == g.present.end()) return false;
            it->second.erase(key);
            if (!it->second.empty()) return false; // another camera still sees it
            g.present.erase(it);
            return true;
        }
    }
    if (pid == 58 || pid == 174) { // each chunk from one camera
        Reader8 r{data};
        r.uv();
        int x, z, dim;
        if (pid == 58) {
            x   = static_cast<int>(r.sv());
            z   = static_cast<int>(r.sv());
            dim = static_cast<int>(r.sv());
        } else {
            r.byte(); // cache flag
            dim = static_cast<int>(r.sv());
            x   = static_cast<int>(r.le32());
            r.le32();
            z = static_cast<int>(r.le32());
        }
        if (!r.ok) return primary;
        auto k = groupChunkKey(dim, x, z);
        if (pid == 58) {
            auto [it, fresh] = g.chunkOwner.try_emplace(k, key);
            if (!fresh && it->second != key) return false;
            it->second = key;
            return true;
        }
        auto it = g.chunkOwner.find(k);
        return it != g.chunkOwner.end() && it->second == key;
    }
    // The same block change / movement seen by two cameras: once.
    auto h           = std::hash<std::string_view>{}(data);
    auto [it, fresh] = g.seen.try_emplace(h, now);
    if (!fresh && now - it->second < std::chrono::seconds(2)) return false;
    it->second = now;
    return true;
}

void BeousMod::runWide(Clock::time_point now) {
    constexpr int  kBuildPerRun = 16; // chunks serialized per run (4 runs a second)
    constexpr auto kTileTimeout = std::chrono::seconds(45);
    constexpr int  kMargin      = 5; // chunks loaded around a tile so that its border chunks get decorated
    struct Taken {
        std::uint64_t              key;
        std::unique_ptr<WideJob>   job;
        std::shared_ptr<Recording> rec;
        std::string                player;
    };
    std::vector<Taken> taken;
    {
        std::lock_guard lock(mMutex);
        for (auto& [k, c] : mConns)
            if (c.wide && c.recording) taken.push_back({k, std::move(c.wide), c.recording, c.player});
    }
    if (taken.empty()) return;
    auto level = ll::service::getLevel();
    auto mode  = mWideGenerate ? ChunkSourceViewGenerateMode::GenerateAll
                               : ChunkSourceViewGenerateMode::GenerateTickingAndSavedOnly;
    for (auto& t : taken) {
        auto& job    = *t.job;
        auto  dim    = level ? level->getDimension(job.dimId).lock() : nullptr;
        auto* player = level ? level->getPlayer(t.player) : nullptr;
        if (!dim || !player) continue; // try again next run
        auto& main  = *dim->mChunkSource;
        int   built = 0;
        if (job.view) {
            for (auto it = job.pending.begin(); it != job.pending.end() && built < kBuildPerRun;) {
                auto lc = job.view->getExistingChunk(ChunkPos{it->first, it->second});
                // Blocks are final once the chunk is decorated. The later steps (replacement data for old worlds,
                // light) need the neighbours to be one step further, which the view's margin cannot give every chunk;
                // light is not part of what is sent anyway.
                if (lc && lc->mLoadState->load() < ChunkState::DecorationPostProcessed) lc = nullptr;
                if (lc) {
                    auto packets = buildChunkPackets(*dim, job.dimId, *lc, it->first, it->second);
                    t.rec->packet(now, packets.level);
                    t.rec->packet(now, packets.sub);
                    ++job.written;
                    ++built;
                    it = job.pending.erase(it);
                } else ++it;
            }
            if (!job.pending.empty() && now - job.tileStarted > kTileTimeout) {
                std::map<int, int> states;
                for (auto& [x, z] : job.pending) {
                    auto lc = job.view->getExistingChunk(ChunkPos{x, z});
                    ++states[lc ? static_cast<int>(lc->mLoadState->load()) : -1];
                }
                std::string text;
                for (auto& [st, n] : states) text += std::to_string(st) + ":" + std::to_string(n) + " ";
                getSelf().getLogger().warn("Area: {} chunks could not be loaded (state {})", job.pending.size(), text);
            }
            if (job.pending.empty() || now - job.tileStarted > kTileTimeout) {
                job.skipped += job.pending.size();
                job.pending.clear();
                job.previous.push_back(std::move(job.view));
                while (job.previous.size() > 3) job.previous.pop_front(); // lets BDS unload old tiles
            }
        }
        while (!job.view && !job.tiles.empty()) {
            auto tile = std::move(job.tiles.front());
            job.tiles.pop_front();
            if (tile.chunks.empty()) continue;
            job.view = player->$_createChunkSource(main);
            if (!job.view) {
                job.skipped += tile.chunks.size();
                continue;
            }
            job.pending     = std::move(tile.chunks);
            job.tileStarted = now;
            // kMargin chunks around the tile: a chunk is only decorated once the chunks around it are far enough along.
            job.view->move(
                BlockPos{(tile.x0 - kMargin) * 16, 0, (tile.z0 - kMargin) * 16},
                BlockPos{(tile.x1 + kMargin) * 16 + 15, 0, (tile.z1 + kMargin) * 16 + 15},
                false, // a square, not a circle
                mode,
                [](gsl::span<std::shared_ptr<LevelChunk>>) {},
                nullptr
            );
        }
    }
    std::lock_guard lock(mMutex);
    for (auto& t : taken) {
        auto& job = *t.job;
        if (job.tiles.empty() && !job.view) {
            auto secs = std::chrono::duration_cast<std::chrono::seconds>(now - job.started).count();
            getSelf().getLogger().info(
                "{}: area terrain written ({} chunks, {} unreadable, {} s)",
                t.player,
                job.written,
                job.skipped,
                secs
            );
            continue;
        }
        auto it = mConns.find(t.key);
        if (it != mConns.end() && it->second.recording == t.rec && !it->second.wide) it->second.wide = std::move(t.job);
    }
}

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

// A box cut into views kLoaderTile wide.
std::vector<ChunkBox> loaderTilesOf(ChunkBox const& b, int side) {
    std::vector<ChunkBox> tiles;
    for (int x0 = b.x0; x0 <= b.x1; x0 += side)
        for (int z0 = b.z0; z0 <= b.z1; z0 += side)
            tiles.push_back({x0, z0, std::min(x0 + side - 1, b.x1), std::min(z0 + side - 1, b.z1)});
    return tiles;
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

void BeousMod::onTick() {
    ++mTicks;
    {
        auto now  = Clock::now();
        mTickTime = mLastTick == Clock::time_point{} ? Clock::duration{} : now - mLastTick;
        mLastTick = now;
    }
    startPendingCams();
    tickCams();
    runCarry();
    if (mTicks % 20 == 0) tickSessions();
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
    runWide(now);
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

bool BeousMod::takeInjected(void const* peer, std::string& out) {
    std::lock_guard lock(mInjectMutex);
    auto it = mInject.find(peer);
    if (it == mInject.end() || it->second.packets.empty()) return false;
    out = std::move(it->second.packets.front());
    it->second.packets.pop_front();
    --mInjectCount;
    if (it->second.packets.empty()) mInject.erase(it);
    return true;
}

void BeousMod::onReceiveRaw(std::string& data) {
    std::uint32_t header;
    std::size_t   n;
    if (!readVarUInt(data, header, n)) return;
    int pid = static_cast<int>(header & 1023);
    if (pid == kRequestNetworkSettings && data.size() >= n + 4) {
        auto b    = reinterpret_cast<std::uint8_t const*>(data.data() + n);
        mProtocol = static_cast<int>((b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3]);
    } else if (pid == kClientCacheStatus && data.size() >= n + 1 && armed()) {
        if (data[n] != 0) {
            data[n] = 0;
            ++mForcedCache;
        }
    }
}

void BeousMod::onAuthInput(NetworkIdentifier const& id, Packet const& packet) {
    std::shared_ptr<Recording> rec;
    {
        std::lock_guard lock(mMutex);
        auto            it = mConns.find(id.getHash());
        if (it == mConns.end() || !it->second.recording) return;
        // A grid has one local player: the first camera. The others' input would make it jump between tiles.
        if (it->second.group && it->second.group->primary != id.getHash()) return;
        rec = it->second.recording;
    }
    auto        now = Clock::now();
    std::string raw;
    putVarUInt(raw, static_cast<std::uint32_t>(packet.getId()) & 1023);
    BinaryStream stream(raw);
    packet.write(stream);
    rec->event(
        now,
        nlohmann::json{
            {"e",              "upstream"                                   },
            {"encoding",       "base64"                                     },
            {"recordingPoint", "before-proxy-rewrite"                       },
            {"packetId",       static_cast<int>(packet.getId()) & 1023      },
            {"data",           base64(raw)                                  }
    }
    );
}

void BeousMod::onConnect(NetworkIdentifier const& id, std::string const& name, std::uint64_t rid) {
    std::shared_ptr<Recording> started;
    {
        std::lock_guard lock(mMutex);
        auto            it = mConns.find(id.getHash());
        if (it == mConns.end() || !it->second.pending) return;
        auto armed = mArmed.find(lower(name));
        if (armed == mArmed.end()) {
            mConns.erase(it);
            updateActive();
            return;
        }
        if (auto g = mGroupOfCam.find(lower(name)); g != mGroupOfCam.end() && g->second->rec) {
            // a further camera of a grid: it feeds the recording the first camera started
            if (auto lk = g->second->lostKey.find(lower(name)); lk != g->second->lostKey.end()) {
                // back after leaving: the chunks it recorded and the actors it showed are its own again
                auto old = lk->second, now = id.getHash();
                g->second->lostKey.erase(lk);
                for (auto& [chunk, owner] : g->second->chunkOwner)
                    if (owner == old) owner = now;
                for (auto& [actor, who] : g->second->present)
                    if (who.erase(old)) who.insert(now);
            }
            it->second.pending.reset();
            it->second.recording = g->second->rec;
            it->second.group     = g->second;
            it->second.player    = name;
            it->second.cameraRid = rid;
            mArmed.erase(armed);
            mCamRids.insert(rid);
            mCamHashes.insert(id.getHash());
            ++g->second->joined;
            updateActive();
            getSelf().getLogger().info("{}: joined the recording of {}", name, g->second->name);
            return;
        }
        try {
            auto g  = mGroupOfCam.find(lower(name));
            if (g != mGroupOfCam.end() && !g->second->rec) // the game start so far, kept for parts carried over
                for (auto& [at, data] : it->second.pending->packets) {
                    std::size_t i = 0;
                    bool        ok;
                    auto        pid = static_cast<int>(readVarUInt64(data, i, ok) & 1023);
                    if (ok) noteGroupPacket(*g->second, pid, data, rid, at);
                }
            started = start(name, *it->second.pending, g != mGroupOfCam.end() ? g->second.get() : nullptr);
        } catch (std::exception const& e) {
            getSelf().getLogger().error("{}: cannot start recording: {}", name, e.what());
        }
        mArmed.erase(armed);
        if (started) {
            it->second.pending.reset();
            it->second.recording = started;
            it->second.player    = name;
            it->second.cameraRid = rid;
            if (auto g = mGroupOfCam.find(lower(name)); g != mGroupOfCam.end()) {
                g->second->rec     = started;
                g->second->primary = id.getHash();
                ++g->second->joined;
                it->second.group   = g->second;
                it->second.area    = g->second->area; // what happens in the area beyond the cameras' sight, from BDS
            }
            if (mGroupOfCam.contains(lower(name)) || mCamNames.contains(lower(name))) {
                mCamRids.insert(rid);
                mCamHashes.insert(id.getHash());
            }
        } else {
            mConns.erase(it);
        }
        updateActive();
    }
    if (started) getSelf().getLogger().info("{}: recording started: {}", name, started->path().string());
}

std::shared_ptr<Recording> BeousMod::start(std::string const& name, Pending& pending, Group const* group) {
    std::filesystem::create_directories(mDir);
    std::string safe;
    for (char c : name) safe.push_back(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' ? c : '_');
    if (group) {
        safe.clear();
        for (char c : group->name) safe.push_back(std::isalnum(static_cast<unsigned char>(c)) || c == '_' ? c : '_');
    }
    auto path = mDir
              / (safe + "-" + mServer + "-" + stamp("%Y%m%d-%H%M%S") + (group ? "-p" + std::to_string(group->part) : "")
                 + ".brec");
    nlohmann::ordered_json header{
        {"format",            1                                                            },
        {"mode",              "follow"                                                     },
        {"player",            name                                                         },
        {"bedrockProtocol",   mProtocol.load() ? mProtocol.load() : 2225                   },
        {"startedAt",         stamp("%Y-%m-%dT%H:%M:%SZ")                                  },
        {"midStream",         false                                                        },
        {"connectionMarkers", "identity-v1"                                                },
        {"gapOrder",          "sequence-v1"                                                },
        {"terrainCache",      mForcedCache.load() ? "disabled-for-recorded-connections" : "client-negotiated"},
        {"terrainFill",       "mod-requested-v1"                                           },
        {"recorder",          "levilamina-beous"                                       },
        {"server",            mServer                                                      },
        {"name",              group ? group->name : name                                   },
        {"title",             group ? group->title : name                                  },
        {"part",              group ? group->part : 1                                      },
        {"camera",            group ? "beous-virtual" : "player"                           },
        // For live conversion: the file is flushed as it is written, and these spare the converter a pass over it.
        {"live",              "tail-v1"                                                    },
        {"dimensionAware",    true                                                         },
        {"note",              "downstream as serialized by BDS, plus auxiliary gameplay input"}
    };
    if (group && group->archiveRadius >= 0) header["archiveRadius"] = group->archiveRadius;
    auto rec = std::make_shared<Recording>(path, header.dump(), name, pending.first);
    if (group) rec->maxBytes = group->limitBytes;
    rec->connectionId = "connection-" + std::to_string(++mConnectionSeq);
    rec->event(
        pending.first,
        nlohmann::json{
            {"e",            "server"         },
            {"name",         mServer          },
            {"connectionId", rec->connectionId}
    }
    );
    for (auto& [at, data] : pending.packets) rec->packet(at, data);
    pending.packets.clear();
    return rec;
}

void BeousMod::onDisconnect(NetworkIdentifier const& id) {
    std::shared_ptr<Recording> rec;
    std::uint64_t              filled = 0, answers = 0;
    {
        std::lock_guard lock(mMutex);
        auto            it = mConns.find(id.getHash());
        if (it == mConns.end()) return;
        mCamHashes.erase(id.getHash());
        mCamRids.erase(it->second.cameraRid);
        if (it->second.group && it->second.group->primary != id.getHash()) { // a further grid camera
            // Its cell is no longer seen: tickSessions starts it again into the same file (restartLost).
            auto& g = *it->second.group;
            g.lostKey[lower(it->second.player)] = id.getHash();
            g.rejoin.push_back(it->second.player);
            --g.joined;
            mConns.erase(it);
            updateActive();
            return;
        }
        rec     = std::move(it->second.recording);
        filled  = it->second.fill.requestedSections;
        answers = it->second.fill.withheldResponses;
        mConns.erase(it);
        updateActive();
    }
    if (!rec) return;
    rec->event(Clock::now(), nlohmann::json{{"e", "connection_end"}, {"connectionId", rec->connectionId}});
    rec->finish({});
    {
        std::string text;
        {
            std::lock_guard lock(mMutex);
            for (auto& [pid, n] : mBroadcastCounts) text += std::to_string(pid) + ":" + std::to_string(n) + " ";
            text += "own-skipped:" + std::to_string(mOwnSkipped);
        }
        if (!text.empty()) getSelf().getLogger().info("Picked up from area broadcasts: {}", text);
    }
    getSelf().getLogger().info(
        "{}: left, recording saved ({} sections filled, {} replies): {}",
        rec->player(),
        filled,
        answers,
        rec->path().string()
    );
}

void BeousMod::stopAll(std::string const& reason) {
    std::vector<std::shared_ptr<Recording>> recs;
    {
        std::lock_guard lock(mMutex);
        for (auto& [k, c] : mConns) // a grid's cameras share one recording: once each
            if (c.recording && std::find(recs.begin(), recs.end(), c.recording) == recs.end()) recs.push_back(c.recording);
        mConns.clear();
        mArmed.clear();
        updateActive();
    }
    for (auto& r : recs) {
        r->finish(reason);
        getSelf().getLogger().info("{}: recording saved: {}", r->player(), r->path().string());
    }
}

void BeousMod::readConfig() {
    auto file = getSelf().getModDir() / "config.json";
    nlohmann::json cfg{
        {"server",        "bds"    },
        {"dir",           "records"},
        {"rotateMinutes", 0        },
        {"maxFileMiB",    0        },
        {"maxQueueMiB",   0        },
        {"minFreeMiB",    2048     },
        {"maxCameras",    16       }
    };
    try {
        if (std::filesystem::exists(file)) {
            std::ifstream in(file);
            cfg.update(nlohmann::json::parse(in));
        } else {
            std::ofstream(file) << cfg.dump(2);
        }
    } catch (std::exception const& e) {
        getSelf().getLogger().error("Cannot read config.json (using defaults): {}", e.what());
    }
    mServer   = cfg.value("server", "bds");
    mFillTest      = cfg.value("fillTest", false);
    // 0 (the default): no limit. A session is then one file from start to stop, however long and large; the converter
    // needs several times the file in memory (see README.md).
    mRotateMinutes = std::max(0, cfg.value("rotateMinutes", 0));
    mMaxFileMiB    = cfg.value("maxFileMiB", 0) <= 0 ? 0 : std::max(64, cfg.value("maxFileMiB", 0));
    mMaxQueueMiB   = cfg.value("maxQueueMiB", 0) <= 0 ? 0 : std::max(64, cfg.value("maxQueueMiB", 0));
    mMinFreeMiB    = std::max(256, cfg.value("minFreeMiB", 2048));
    mMaxCameras    = std::clamp(cfg.value("maxCameras", 16), 1, 64);
    if (!cfg.value("squareView", true))
        getSelf().getLogger().warn("squareView=false was removed; cameras always load squares");
    mMargin        = std::clamp(cfg.value("squareMargin", 6), 0, 12);
    mRadiusExtra   = std::clamp(cfg.value("radiusExtra", 1), 0, 16);
    mInnerMargin   = std::clamp(cfg.value("innerMargin", -1), -1, 12);
    gMaxFileBytes  = static_cast<std::uint64_t>(mMaxFileMiB) << 20;
    gMaxQueueBytes = static_cast<std::uint64_t>(mMaxQueueMiB) << 20;
    mWideGenerate = cfg.value("wideGenerate", false);
    mEveryone     = cfg.value("everyoneCanUse", false);
    if (mFillTest) getSelf().getLogger().warn("fillTest: filling terrain without counting the client's own replies (testing only)");
    mDir    = std::filesystem::path(std::u8string_view(
        reinterpret_cast<char8_t const*>(cfg.value("dir", "records").c_str())
    ));
    if (mDir.is_relative()) mDir = getSelf().getModDir() / mDir;
}

// ------------------------------------------------------------------ recording sessions (/beous grid, /beous cam)

// A session is what a person started with one command: an area (grid) or a fixed point (cam), filmed by virtual
// cameras into one recording at a time. It runs for days: every `rotateMinutes` (or when the file grows to
// `maxFileMiB`) the cameras log in again and a new part begins, so every file starts with a real game start.
// Sessions are kept in sessions.json and started again after the server restarts.

// The name alternates between parts ("a"/"b"): the previous part's camera may still be leaving when the next one
// logs in, and two players with one name would be mixed up.
std::string BeousMod::cameraName(Session const& s, int index) const {
    std::string part = (s.part % 2) ? "a" : "b";
    return s.kind == "cam" ? "Cam_" + s.name + part : "Cam_" + s.name + "_" + std::to_string(index) + part;
}

std::vector<BeousMod::Cell> BeousMod::splitArea(AreaBounds const& a, int nx, int nz) const {
    std::vector<Cell> cells;
    int const         w = a.cx1 - a.cx0 + 1, h = a.cz1 - a.cz0 + 1;
    nx = std::clamp(nx, 1, w), nz = std::clamp(nz, 1, h);
    int const inner = mInnerMargin < 0 ? mMargin : mInnerMargin;
    // Cell i spans [edge(i), edge(i + 1)): the edges rounded from equal parts.
    auto edge = [](int origin, int size, int parts, int i) { return origin + (2 * i * size + parts) / (2 * parts); };
    for (int j = 0; j < nz; ++j)
        for (int i = 0; i < nx; ++i) {
            Cell c{};
            c.x0 = edge(a.cx0, w, nx, i), c.x1 = edge(a.cx0, w, nx, i + 1) - 1;
            c.z0 = edge(a.cz0, h, nz, j), c.z1 = edge(a.cz0, h, nz, j + 1) - 1;
            c.cx = (c.x0 + c.x1) >> 1, c.cz = (c.z0 + c.z1) >> 1; // floor, also below 0
            c.win.hx  = std::max(c.cx - c.x0, c.x1 - c.cx) + 1;
            c.win.hz  = std::max(c.cz - c.z0, c.z1 - c.cz) + 1;
            c.win.mx0 = i > 0 ? inner : mMargin, c.win.mx1 = i + 1 < nx ? inner : mMargin;
            c.win.mz0 = j > 0 ? inner : mMargin, c.win.mz1 = j + 1 < nz ? inner : mMargin;
            cells.push_back(c);
        }
    return cells;
}

std::pair<int, int> BeousMod::autoSplit(AreaBounds const& a, int maxCams) const {
    int const w = a.cx1 - a.cx0 + 1, h = a.cz1 - a.cz0 + 1;
    std::pair<int, int> best{0, 0};
    long long           bestCost = 0;
    for (int nx = 1; nx <= std::min(maxCams, w); ++nx) {
        if ((w + nx - 1) / nx > kMaxTile) continue;
        for (int nz = 1; nx * nz <= maxCams && nz <= h; ++nz) {
            if ((h + nz - 1) / nz > kMaxTile) continue;
            constexpr long long kCameraCost = 256;
            long long           cost        = 0;
            for (auto& c : splitArea(a, nx, nz)) {
                auto const& v = c.win;
                cost += kCameraCost + (2LL * v.hx + 1 + v.mx0 + v.mx1) * (2LL * v.hz + 1 + v.mz0 + v.mz1);
            }
            if (!best.first || cost < bestCost || (cost == bestCost && nx * nz < best.first * best.second))
                best = {nx, nz}, bestCost = cost;
        }
    }
    return best;
}

void BeousMod::startCameras(Session& s) {
    auto group   = std::make_shared<Group>();
    group->name  = s.name;
    group->title = s.title;
    group->part  = s.part + 1;
    group->area  = s.area;
    struct Spot {
        std::string             name;
        float                   x, y, z;
        Window                  win;
        std::deque<ChunkBox>    loaderTiles;
        int                     radius;
    };
    std::vector<Spot> spots;
    if (s.kind == "grid") {
        auto cells = splitArea(s.area, s.cellsX, s.cellsZ);
        bool loaders = false;
        for (auto& c : cells) {
            spots.push_back(
                {cameraName(s, static_cast<int>(spots.size()) + 1), c.cx * 16 + 8.0f, 150.0f, c.cz * 16 + 8.0f, c.win, {},
                 cameraRadius(c.win.half())}
            );
            loaders = loaders || needsLoaders(c.win);
        }
        // One set of small views for the whole grid (its area and every camera's margin), each opened by the camera
        // nearest to it once that camera is placed: each camera loading its own rectangle and margin loaded the
        // chunks between two cameras twice or more (64x64 chunks in 16 cameras: 64 views, up to 4 cameras for a
        // chunk; until 2026-11-24). All of them opened by the first camera made the far cameras wait (2026-11-24).
        if (loaders && !cells.empty()) {
            ChunkBox b{INT_MAX, INT_MAX, INT_MIN, INT_MIN};
            for (auto& c : cells) {
                b.x0 = std::min(b.x0, c.cx - c.win.hx - c.win.mx0), b.x1 = std::max(b.x1, c.cx + c.win.hx + c.win.mx1);
                b.z0 = std::min(b.z0, c.cz - c.win.hz - c.win.mz0), b.z1 = std::max(b.z1, c.cz + c.win.hz + c.win.mz1);
            }
            for (auto& t : loaderTilesOf(b, kLoaderTile)) {
                std::size_t best = 0;
                long long   bestD = LLONG_MAX;
                for (std::size_t k = 0; k < cells.size(); ++k) {
                    long long dx = t.x0 + t.x1 - 2LL * cells[k].cx, dz = t.z0 + t.z1 - 2LL * cells[k].cz;
                    if (dx * dx + dz * dz < bestD) bestD = dx * dx + dz * dz, best = k;
                }
                spots[best].loaderTiles.push_back(t);
            }
        }
    } else {
        int    cx = static_cast<int>(std::floor(s.x)) >> 4, cz = static_cast<int>(std::floor(s.z)) >> 4;
        Window w{s.radius, s.radius, mMargin, mMargin, mMargin, mMargin};
        spots.push_back({cameraName(s, 1), s.x, s.y, s.z, w, {}, cameraRadius(s.radius)});
        if (needsLoaders(w))
            for (auto& t : loaderTilesOf({cx - w.hx - mMargin, cz - w.hz - mMargin, cx + w.hx + mMargin, cz + w.hz + mMargin}, kLoaderTile))
                spots[0].loaderTiles.push_back(t);
    }
    int radius = 0;
    for (auto& sp : spots) radius = std::max(radius, sp.radius);
    {
        // A part starts with the whole terrain (about 24 KiB a chunk): a large area's parts get room for twice that,
        // so that a part is not mostly its own start (129x129 chunks: 341 MB of terrain, 780 MiB a part).
        long long cells = s.kind == "grid"
                            ? static_cast<long long>(s.area.cx1 - s.area.cx0 + 1) * (s.area.cz1 - s.area.cz0 + 1)
                            : (2LL * s.radius + 1) * (2LL * s.radius + 1);
        auto base = static_cast<std::uint64_t>(mMaxFileMiB) << 20;
        auto want = static_cast<std::uint64_t>(cells) * (48u << 10);
        group->limitBytes = base ? std::max(base, want) : 0; // maxFileMiB 0: no limit
        if (base && want > base)
            getSelf().getLogger().info(
                "{}: large area, raising the size limit per part to {} MiB (configured: {} MiB)",
                s.name,
                group->limitBytes >> 20,
                mMaxFileMiB
            );
    }
    {
        // Chunks: each camera's view distance around it (and the grid's area). Centres: the cameras, and the origin the converter
        // also counts. The converter still grows the radius if a packet goes beyond this.
        long long x0 = 0, x1 = 0, z0 = 0, z1 = 0, cx0 = 0, cx1 = 0, cz0 = 0, cz1 = 0;
        bool      first = true;
        for (auto& sp : spots) {
            long long cx = static_cast<long long>(std::floor(sp.x)) >> 4, cz = static_cast<long long>(std::floor(sp.z)) >> 4;
            if (first) x0 = x1 = cx, z0 = z1 = cz, first = false;
            x0  = std::min(x0, cx - sp.radius), x1 = std::max(x1, cx + sp.radius);
            z0  = std::min(z0, cz - sp.radius), z1 = std::max(z1, cz + sp.radius);
            cx0 = std::min(cx0, cx), cx1 = std::max(cx1, cx), cz0 = std::min(cz0, cz), cz1 = std::max(cz1, cz);
        }
        if (s.kind == "grid") {
            x0 = std::min<long long>(x0, s.area.cx0), x1 = std::max<long long>(x1, s.area.cx1);
            z0 = std::min<long long>(z0, s.area.cz0), z1 = std::max<long long>(z1, s.area.cz1);
        }
        if (!first) {
            long long r = std::max({std::llabs(x0 - cx1), std::llabs(x1 - cx0), std::llabs(z0 - cz1), std::llabs(z1 - cz0)});
            group->archiveRadius = r > (INT_MAX / 32) ? -1 : static_cast<int>(r);
        }
    }
    s.group       = group;
    s.part        = group->part;
    s.partStarted = Clock::now();
    {
        std::lock_guard lock(mMutex);
        mGroups[lower(s.name)] = group;
        for (auto& sp : spots) {
            group->cams.push_back(sp.name);
            mGroupOfCam[lower(sp.name)] = group;
            mArmed[lower(sp.name)]      = sp.name;
            mCamNames.insert(lower(sp.name));
        }
        updateActive();
    }
    auto* logger = &getSelf().getLogger();
    int   proto  = mProtocol.load() ? mProtocol.load() : 2225;
    s.spots.clear();
    for (auto& sp : spots) {
        s.spots[lower(sp.name)] = {sp.x, sp.y, sp.z, sp.win, {sp.loaderTiles.begin(), sp.loaderTiles.end()}, sp.radius};
        auto client = std::make_shared<VirtualClient>(sp.name, proto, [logger](std::string const& m) {
            logger->info("Camera {}", m);
        });
        client->chunkRadius = sp.radius;
        std::lock_guard lock(mCamMutex);
        mPendingCams.push_back({client, sp.x, sp.y, sp.z, s.dim, sp.win, std::move(sp.loaderTiles), group, s.name});
        mPendingCount = static_cast<int>(mPendingCams.size());
    }
    logger->info("{}: starting part {} with {} cameras, asking for view distance {}", s.name, s.part, spots.size(), radius);
}

// Ends the current part: the recording is saved and the cameras leave.
// Under mMutex. What the primary camera of a group receives, kept for carryOver.
void BeousMod::noteGroupPacket(Group& g, int pid, std::string const& data, std::uint64_t cameraRid, Clock::time_point now) {
    constexpr std::size_t kMaxStart = 64u << 20;
    if (!g.startDone) {
        if (g.startBytes + data.size() > kMaxStart) { // not a game start we can keep: parts start the cameras again
            g.startPackets.clear();
            g.startDone = true;
        } else {
            g.startPackets.emplace_back(now, data);
            g.startBytes += data.size();
            if (pid == 2) { // PlayStatus (big-endian status): 3 = PlayerSpawn, the end of the game start
                std::size_t i = 0;
                bool        ok;
                readVarUInt64(data, i, ok);
                if (ok && i + 4 <= data.size() && !data[i] && !data[i + 1] && !data[i + 2]
                    && static_cast<std::uint8_t>(data[i + 3]) == 3)
                    g.startDone = true;
            }
        }
    }
    switch (pid) {
    case 10:  // SetTime
    case 43:  // SetSpawnPosition
    case 60:  // SetDifficulty
    case 62:  // SetPlayerGameType
    case 72:  // GameRulesChanged
    case 121: // NetworkChunkPublisherUpdate
    case 187: // UpdateAbilities
    case 188: // UpdateAdventureSettings
        g.lastState[pid] = data;
        break;
    case 19: { // MovePlayer of the camera itself (where it was put)
        std::size_t i = 0;
        bool        ok;
        readVarUInt64(data, i, ok);
        auto rid = ok ? readVarUInt64(data, i, ok) : 0;
        if (ok && rid == cameraRid) g.lastState[19] = data;
        break;
    }
    case 63: // PlayerList
        if (g.playerList.size() < 4096) g.playerList.push_back(data);
        break;
    default:
        break;
    }
}

// A part that is long or large enough continues in a new file with the same cameras (no new login): the file starts
// with the game start the primary camera received, the state it has now (where it is, its game mode, the chunk
// publisher, time, ...), the player list, the actors the recording shows and, over the next ticks, every chunk the
// recording has, as the world holds it now (runCarry). False: not possible, the cameras are started again.
bool BeousMod::carryOver(Session& s) {
    auto level = ll::service::getLevel();
    if (!level || !level->getDimension(s.dim).lock()) return false;
    auto                             now = Clock::now();
    std::shared_ptr<Recording>       old, rec;
    std::vector<std::uint64_t>       actors;
    std::vector<std::pair<int, int>> chunks;
    std::string                      spawn;
    std::size_t                      spawnAfter = 0;
    {
        std::lock_guard lock(mMutex);
        auto            g = s.group;
        if (!g || !g->rec || !g->startDone || g->startPackets.empty() || g->lost) return false;
        auto primary = mConns.find(g->primary);
        if (primary == mConns.end() || primary->second.player.empty()) return false;
        old     = g->rec;
        g->part = s.part + 1;
        Pending start0;
        start0.first = now;
        // Without the chunks the camera got at the world spawn: written at one moment together with where the camera
        // is now, they would come after its chunk publisher moved, and the converter would wait for them in vain.
        // PlayStatus PlayerSpawn waits for the terrain (runCarry): the converter starts the replay at the spawn, with
        // the chunks announced before it.
        for (auto& [at, data] : g->startPackets) {
            std::size_t i = 0;
            bool        ok;
            auto        pid = static_cast<int>(readVarUInt64(data, i, ok) & 1023);
            if (ok && (pid == kLevelChunk || pid == kSubChunk)) continue;
            if (ok && pid == 2 && i + 4 <= data.size() && static_cast<std::uint8_t>(data[i + 3]) == 3) {
                spawn = data;
                continue;
            }
            start0.packets.emplace_back(now, data);
        }
        try {
            rec = start(primary->second.player, start0, g.get());
        } catch (std::exception const& e) {
            g->part = s.part;
            getSelf().getLogger().error("{}: cannot create the file for the next part: {}", s.name, e.what());
            return false;
        }
        rec->event(now, nlohmann::json{{"e", "carried_over"}, {"fromPart", s.part}});
        for (auto& data : g->playerList) rec->packet(now, data);
        for (int pid : {62, 187, 188, 43, 60, 72, 10, 19, 121})
            if (auto it = g->lastState.find(pid); it != g->lastState.end()) rec->packet(now, it->second);
        for (auto& [rid, who] : g->present) actors.push_back(rid);
        // Only the area the session records: the chunks a camera got at the world spawn before it was put in place
        // are outside its chunk publisher now, and the converter would wait for them in vain.
        auto sign28 = [](std::uint32_t v) { return static_cast<int>(v << 4) >> 4; };
        int  ccx = static_cast<int>(std::floor(s.x)) >> 4, ccz = static_cast<int>(std::floor(s.z)) >> 4;
        auto inArea = [&](int x, int z) {
            return s.kind == "grid" ? s.area.containsChunk(s.dim, x, z)
                                    : std::abs(x - ccx) <= s.radius && std::abs(z - ccz) <= s.radius;
        };
        for (auto& [k, owner] : g->chunkOwner) {
            if (static_cast<int>(k >> 56) != static_cast<int>(static_cast<std::uint8_t>(s.dim))) continue;
            int x = sign28(static_cast<std::uint32_t>((k >> 28) & 0x0fffffffu));
            int z = sign28(static_cast<std::uint32_t>(k & 0x0fffffffu));
            if (inArea(x, z)) chunks.emplace_back(x, z);
        }
        // Nearest the camera first. Only the chunks around it come before PlayerSpawn, as at a real join: the
        // converter's translator stalls with the whole area (thousands of chunks) before the spawn.
        int px = s.kind == "grid" ? (s.area.cx0 + s.area.cx1) / 2 : ccx, pz = s.kind == "grid" ? (s.area.cz0 + s.area.cz1) / 2 : ccz;
        if (auto it = g->lastState.find(19); it != g->lastState.end()) { // MovePlayer: id, runtime id, position
            auto&       d = it->second;
            std::size_t i = 0;
            bool        ok;
            readVarUInt64(d, i, ok);
            if (ok) readVarUInt64(d, i, ok);
            if (ok && i + 12 <= d.size()) {
                float fx, fz;
                std::memcpy(&fx, d.data() + i, 4);
                std::memcpy(&fz, d.data() + i + 8, 4);
                if (std::isfinite(fx) && std::isfinite(fz)) {
                    px = static_cast<int>(std::floor(fx)) >> 4;
                    pz = static_cast<int>(std::floor(fz)) >> 4;
                }
            }
        }
        auto away = [&](std::pair<int, int> const& c) { return std::max(std::abs(c.first - px), std::abs(c.second - pz)); };
        std::stable_sort(chunks.begin(), chunks.end(), [&](auto const& a, auto const& b) { return away(a) < away(b); });
        spawnAfter = static_cast<std::size_t>(
            std::count_if(chunks.begin(), chunks.end(), [&](auto const& c) { return away(c) <= VirtualClient::kJoinRadius; })
        );
        if (!spawnAfter) spawnAfter = std::min<std::size_t>(chunks.size(), 1);
        for (auto& [k, c] : mConns)
            if (c.recording == old) c.recording = rec;
        g->rec = rec;
        g->seen.clear();
        g->coverageChecked = false;
        s.part             = g->part;
    }
    int added = 0;
    for (auto rid : actors) {
        auto* actor = level->getRuntimeEntity(ActorRuntimeID{rid}, false);
        if (!actor) continue;
        auto packet = actor->tryCreateAddActorPacket();
        if (!packet) continue;
        std::string bytes;
        putVarUInt(bytes, static_cast<std::uint32_t>(packet->getId()) & 1023);
        BinaryStream stream(bytes);
        packet->write(stream);
        rec->packet(now, bytes);
        ++added;
    }
    old->finish({});
    s.files.push_back(old->path().filename().string());
    s.partStarted = now;
    getSelf().getLogger().info(
        "{}: part {} saved: {}. Cameras stay; continuing as part {} ({} entities, {} terrain chunks to carry over)",
        s.name,
        s.part - 1,
        old->path().filename().string(),
        s.part,
        added,
        chunks.size()
    );
    mCarry.push_back({rec, s.name, s.dim, std::move(chunks), 0, 0, 0, now, std::move(spawn), spawnAfter});
    return true;
}

// The terrain of carried-over parts: a few milliseconds of every tick.
void BeousMod::runCarry() {
    if (mCarry.empty()) return;
    auto  level    = ll::service::getLevel();
    auto  deadline = Clock::now() + std::chrono::milliseconds(8);
    auto& job      = mCarry.front();
    auto  dim      = level ? level->getDimension(job.dim).lock() : nullptr;
    bool  stop     = !dim || job.rec->stopped();
    if (!stop) {
        auto& source = *dim->mChunkSource;
        while (job.next < job.chunks.size() && Clock::now() < deadline) {
            auto [x, z] = job.chunks[job.next++];
            auto lc     = source.getExistingChunk(ChunkPos{x, z});
            if (!lc || lc->mLoadState->load() < ChunkState::DecorationPostProcessed) {
                ++job.missing;
                continue;
            }
            auto packets = buildChunkPackets(*dim, job.dim, *lc, x, z);
            auto at      = Clock::now();
            job.rec->packet(at, packets.level);
            job.rec->packet(at, packets.sub);
            ++job.written;
            if (job.next >= job.spawnAfter && !job.spawn.empty()) job.rec->packet(at, std::exchange(job.spawn, {}));
        }
    }
    if (stop || job.next >= job.chunks.size()) {
        if (!job.spawn.empty()) job.rec->packet(Clock::now(), std::exchange(job.spawn, {}));
        getSelf().getLogger().info(
            "{}: terrain carried over to the next part ({} chunks, {} not loaded, {} s)",
            job.name,
            job.written,
            job.missing,
            std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - job.started).count()
        );
        mCarry.pop_front();
    }
}

void BeousMod::stopCameras(Session& s, std::string const& reason) {
    std::shared_ptr<Recording> rec;
    std::vector<std::string>   cams;
    if (s.group) { // cameras of this part that have not logged in yet never will
        std::lock_guard lock(mCamMutex);
        std::erase_if(mPendingCams, [&](PendingCam const& p) { return p.group == s.group; });
        mPendingCount = static_cast<int>(mPendingCams.size());
    }
    {
        std::lock_guard lock(mMutex);
        if (!s.group) return;
        rec  = s.group->rec;
        cams = s.group->cams;
        for (auto& cam : cams) {
            mGroupOfCam.erase(lower(cam));
            mArmed.erase(lower(cam));
        }
        for (auto it = mConns.begin(); it != mConns.end();) {
            if (it->second.group != s.group) {
                ++it;
                continue;
            }
            mCamHashes.erase(it->first);
            mCamRids.erase(it->second.cameraRid);
            it = mConns.erase(it);
        }
        mGroups.erase(lower(s.name));
        updateActive();
    }
    if (rec) {
        rec->finish(reason);
        s.files.push_back(rec->path().filename().string());
        getSelf().getLogger().info("{}: part {} saved: {}", s.name, s.part, rec->path().filename().string());
    }
    if (auto level = ll::service::getLevel())
        for (auto& cam : cams)
            if (auto* pl = level->getPlayer(cam)) pl->disconnect("Recording finished");
    s.group.reset();
}

void BeousMod::saveSessions() {
    nlohmann::json list = nlohmann::json::array();
    for (auto& [k, s] : mSessions)
        list.push_back({
            {"name",   s.name                                                   },
            {"kind",   s.kind                                                   },
            {"title",  s.title                                                  },
            {"dim",    s.dim                                                    },
            {"area",   {s.area.cx0, s.area.cz0, s.area.cx1, s.area.cz1}         },
            {"cells",  {s.cellsX, s.cellsZ}                                     },
            {"pos",    {s.x, s.y, s.z}                                          },
            {"radius", s.radius                                                 },
            {"part",   s.part                                                   }
        });
    try {
        // a crash while writing must not leave a broken file: write beside it, then replace
        auto file = getSelf().getModDir() / "sessions.json", tmp = getSelf().getModDir() / "sessions.json.tmp";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            out << list.dump(2);
            if (!out.flush()) throw std::runtime_error("write");
        }
        std::filesystem::rename(tmp, file);
    } catch (...) {
        getSelf().getLogger().error("Cannot write sessions.json (recording will not resume after a restart)");
    }
}

void BeousMod::loadSessions() {
    auto file = getSelf().getModDir() / "sessions.json";
    if (!std::filesystem::exists(file)) return;
    try {
        std::ifstream in(file);
        for (auto& j : nlohmann::json::parse(in)) {
            Session s;
            s.name   = j.at("name").get<std::string>();
            s.kind   = j.at("kind").get<std::string>();
            s.title  = j.value("title", s.name);
            s.dim    = j.value("dim", 0);
            auto a   = j.at("area");
            s.area   = AreaBounds{s.dim, a[0].get<int>(), a[1].get<int>(), a[2].get<int>(), a[3].get<int>()};
            if (j.contains("cells")) {
                s.cellsX = j["cells"][0].get<int>(), s.cellsZ = j["cells"][1].get<int>();
            } else { // before 2026-11-24: square cells of "tile" chunks
                std::tie(s.cellsX, s.cellsZ) = cellsFor(s.area, std::max(2, j.value("tile", 16)));
            }
            auto p   = j.at("pos");
            s.x      = p[0].get<float>();
            s.y      = p[1].get<float>();
            s.z      = p[2].get<float>();
            s.radius = j.value("radius", 8);
            s.part   = j.value("part", 0);
            mToRestore.push_back(s);
        }
    } catch (std::exception const& e) {
        getSelf().getLogger().error("Cannot read sessions.json: {}", e.what());
        return;
    }
}

// First tick: sessions that were running when the server stopped start again (unless started anew meanwhile).
void BeousMod::restoreSessions() {
    for (auto& s : mToRestore) {
        if (mSessions.contains(lower(s.name))) continue;
        getSelf().getLogger().info("{}: resuming recording after the server restart", s.name);
        auto& slot = mSessions[lower(s.name)] = s;
        startCameras(slot);
    }
    mToRestore.clear();
    saveSessions();
}

// A grid camera other than the first that left (kicked, crashed) is started again into the same file, once its old
// player is gone, at most once a minute per camera. Until 2026-11-25 this split the recording and started all
// cameras again.
void BeousMod::restartLost(Session& s) {
    if (!s.group) return;
    std::vector<std::string> names;
    {
        std::lock_guard lock(mMutex);
        names = s.group->rejoin;
    }
    if (names.empty()) return;
    auto level = ll::service::getLevel();
    int  proto = mProtocol.load() ? mProtocol.load() : 2225;
    for (auto& name : names) {
        if (level && level->getPlayer(name)) continue; // still leaving
        {
            std::lock_guard lock(mCamMutex);
            bool there = std::any_of(mCams.begin(), mCams.end(), [&](Cam const& c) {
                return c.client->name() == name && !c.client->closed();
            }) || std::any_of(mPendingCams.begin(), mPendingCams.end(), [&](PendingCam const& p) {
                return p.client->name() == name;
            });
            if (there) continue;
        }
        auto spot = s.spots.find(lower(name));
        if (spot != s.spots.end() && Clock::now() - spot->second.restarted < std::chrono::minutes(1)) continue;
        {
            std::lock_guard lock(mMutex);
            std::erase(s.group->rejoin, name);
            if (spot == s.spots.end()) {
                s.group->lost = true; // nowhere to put it: split as before
                continue;
            }
            mArmed[lower(name)] = name;
            updateActive();
        }
        auto& sp     = spot->second;
        sp.restarted = Clock::now();
        auto* logger = &getSelf().getLogger();
        auto  client = std::make_shared<VirtualClient>(name, proto, [logger](std::string const& m) {
            logger->info("Camera {}", m);
        });
        client->chunkRadius = sp.radius;
        {
            std::lock_guard lock(mCamMutex);
            mPendingCams.push_back(
                {client, sp.x, sp.y, sp.z, s.dim, sp.win, {sp.loaderTiles.begin(), sp.loaderTiles.end()}, s.group, s.name}
            );
            mPendingCount = static_cast<int>(mPendingCams.size());
        }
        logger->warn("{}: camera {} left, adding it back to the same recording", s.name, name);
    }
}

// Every second: parts that are long or large enough, a disk that is nearly full, cameras that are gone.
void BeousMod::tickSessions() {
    if (!mRestored) {
        mRestored = true;
        restoreSessions();
    }
    {
        std::lock_guard lock(mCamMutex);
        auto before = mCams.size();
        std::erase_if(mCams, [](Cam const& c) { return c.client->closed(); });
        mCamCount = static_cast<int>(mCams.size());
        if (mCams.size() != before) {
            rebuildSquareViews();
            rebuildCamIndex();
        }
    }
    if (mSessions.empty() && !active()) return;
    std::error_code ec;
    auto            space = std::filesystem::space(mDir, ec);
    if (!ec && space.available < static_cast<std::uintmax_t>(mMinFreeMiB) << 20) {
        getSelf().getLogger().error("Free disk space is below {} MiB, stopping all recordings", mMinFreeMiB);
        for (auto& [k, s] : mSessions) stopCameras(s, "disk-low");
        mSessions.clear();
        saveSessions();
        stopAll("disk-low"); // follow recordings too
        return;
    }
    for (auto& [k, s] : mSessions) {
        auto rec = s.group ? s.group->rec : nullptr;
        if (!rec) continue;
        restartLost(s);
        bool old   = mRotateMinutes > 0 && rec->elapsedMs() >= static_cast<std::uint64_t>(mRotateMinutes) * 60000;
        bool large = rec->limit() && rec->written() >= rec->limit() / 10 * 9;
        bool lost = false, missing = false;
        {
            std::lock_guard lock(mMutex);
            // not sooner than a minute into the part, so a camera that keeps failing does not split every second
            lost    = s.group->lost && Clock::now() - s.partStarted >= std::chrono::minutes(1);
            missing = !s.group->warnedMissing && s.group->joined < static_cast<int>(s.group->cams.size())
                   && Clock::now() - s.partStarted >= std::chrono::minutes(1);
            if (missing) s.group->warnedMissing = true;
            // Two minutes in, every chunk of a grid's area should be in the recording (cameras' windows, square or
            // round, must cover their cells). Checked once per part; a shortfall is only reported.
            if (s.kind == "grid" && !s.group->coverageChecked && Clock::now() - s.partStarted >= std::chrono::minutes(2)) {
                s.group->coverageChecked = true;
                int want = 0, have = 0;
                for (int x = s.area.cx0; x <= s.area.cx1; ++x)
                    for (int z = s.area.cz0; z <= s.area.cz1; ++z, ++want)
                        have += s.group->chunkOwner.contains(groupChunkKey(s.dim, x, z)) ? 1 : 0;
                if (have < want)
                    getSelf().getLogger().warn(
                        "{}: of {} chunks in the area, {} are not in the recording (view distance or square window may not be in effect)",
                        s.name,
                        want,
                        want - have
                    );
                else getSelf().getLogger().info("{}: all {} chunks of the area are in the recording", s.name, want);
            }
        }
        if (missing)
            getSelf().getLogger().warn(
                "{}: of {} cameras only {} joined (cells without a camera are not recorded)",
                s.name,
                s.group->cams.size(),
                s.group->joined
            );
        if (!old && !large && !lost && !rec->stopped()) continue;
        getSelf().getLogger().info(
            "{}: splitting the recording ({})",
            s.name,
            old ? "time" : large ? "size" : lost ? "a camera left" : "writing stopped"
        );
        // A part that is only long or large keeps its cameras (see carryOver); anything else starts them again.
        if ((old || large) && !lost && !rec->stopped() && carryOver(s)) {
            saveSessions();
            continue;
        }
        stopCameras(s, {});
        startCameras(s);
        saveSessions();
    }
}

// ------------------------------------------------------------------ /beous

struct GridParam {
    std::string                        name;
    int                                x1, z1, x2, z2;
    ll::command::Optional<int>         tile;
};

struct CamParam {
    std::string                        name;
    float                              x, y, z;
    ll::command::Optional<int>         radius;
};

struct NameParam {
    std::string name;
};

struct TitleParam {
    std::string name;
    std::string title;
};

bool validName(std::string const& n) {
    if (n.empty() || n.size() > 8) return false;
    return std::all_of(n.begin(), n.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; });
}

struct Commands {
    static int dimOf(CommandOrigin const& origin) {
        auto* e = origin.getEntity();
        return e ? e->getDimensionId().mValue : 0;
    }

    static void registerAll(BeousMod& mod) {
        using namespace ll::command;
        auto& cmd = CommandRegistrar::getInstance(false).getOrCreateCommand(
            "beous",
            "Record replays inside BDS (virtual cameras, follow)",
            mod.mEveryone ? CommandPermissionLevel::Any : CommandPermissionLevel::GameDirectors
        );

        // /beous grid <name> <x1> <z1> <x2> <z2> [tile] [title]
        cmd.overload<GridParam>()
            .text("grid")
            .required("name")
            .required("x1")
            .required("z1")
            .required("x2")
            .required("z2")
            .optional("tile")
            .execute([&mod](CommandOrigin const& origin, CommandOutput& output, GridParam const& p) {
                if (!validName(p.name)) {
                    output.error("A recording name is up to 8 letters, digits or _");
                    return;
                }
                BeousMod::Session s;
                s.name  = p.name;
                s.kind  = "grid";
                s.title = p.name;
                s.dim   = dimOf(origin);
                s.area  = AreaBounds{
                    s.dim,
                    std::min(p.x1, p.x2) >> 4,
                    std::min(p.z1, p.z2) >> 4,
                    std::max(p.x1, p.x2) >> 4,
                    std::max(p.z1, p.z2) >> 4
                };
                if (mod.mSessions.contains(lower(p.name))) {
                    output.error("{} is already recording", p.name);
                    return;
                }
                int freeCams = mod.mMaxCameras - mod.camerasInUse();
                std::pair<int, int> split{0, 0};
                if (p.tile) {
                    int tile = *p.tile.as_ptr();
                    if (tile < 2 || tile > BeousMod::kMaxTile) {
                        output.error("A cell is 2 to {} chunks (omit for automatic)", BeousMod::kMaxTile);
                        return;
                    }
                    split = BeousMod::cellsFor(s.area, tile);
                } else if (!(split = mod.autoSplit(s.area, freeCams)).first) {
                    output.error("The area is too large ({} cameras in total, {} left). Use a smaller area", mod.mMaxCameras, freeCams);
                    return;
                }
                std::tie(s.cellsX, s.cellsZ) = split;
                int cams = s.cellsX * s.cellsZ;
                if (cams > freeCams) {
                    output.error(
                        "This needs {} cameras ({} in total). Use larger cells or a smaller area",
                        mod.camerasInUse() + cams,
                        mod.mMaxCameras
                    );
                    return;
                }
                auto cells = mod.splitArea(s.area, s.cellsX, s.cellsZ);
                int  cw = 0, ch = 0, radius = 0;
                for (auto& c : cells)
                    cw = std::max(cw, c.x1 - c.x0 + 1), ch = std::max(ch, c.z1 - c.z0 + 1),
                    radius = std::max(radius, mod.cameraRadius(c.win.half()));
                auto& slot = mod.mSessions[lower(p.name)] = s;
                mod.startCameras(slot);
                mod.saveSessions();
                output.success(
                    "{}: recording {}×{} chunks (x {} to {}, z {} to {}) with {} cameras ({}×{}); largest cell {}×{}, camera view distance {}",
                    p.name,
                    s.area.cx1 - s.area.cx0 + 1,
                    s.area.cz1 - s.area.cz0 + 1,
                    s.area.cx0 * 16,
                    s.area.cx1 * 16 + 15,
                    s.area.cz0 * 16,
                    s.area.cz1 * 16 + 15,
                    cams,
                    s.cellsX,
                    s.cellsZ,
                    cw,
                    ch,
                    radius
                );
            });

        // /beous cam <name> <x> <y> <z> [radius] [title]: one fixed virtual camera
        cmd.overload<CamParam>()
            .text("cam")
            .required("name")
            .required("x")
            .required("y")
            .required("z")
            .optional("radius")
            .execute([&mod](CommandOrigin const& origin, CommandOutput& output, CamParam const& p) {
                if (!validName(p.name)) {
                    output.error("A recording name is up to 8 letters, digits or _");
                    return;
                }
                if (mod.mSessions.contains(lower(p.name))) {
                    output.error("{} is already recording", p.name);
                    return;
                }
                if (mod.camerasInUse() + 1 > mod.mMaxCameras) {
                    output.error("At most {} cameras in total", mod.mMaxCameras);
                    return;
                }
                BeousMod::Session s;
                s.name   = p.name;
                s.kind   = "cam";
                s.title  = p.name;
                s.dim    = dimOf(origin);
                s.x      = p.x;
                s.y      = p.y;
                s.z      = p.z;
                s.radius = std::clamp(p.radius ? *p.radius.as_ptr() : 8, 2, BeousMod::kMaxBigHalf);
                int cx = static_cast<int>(std::floor(p.x)) >> 4, cz = static_cast<int>(std::floor(p.z)) >> 4;
                s.area = AreaBounds{s.dim, cx - s.radius, cz - s.radius, cx + s.radius, cz + s.radius};
                auto& slot = mod.mSessions[lower(p.name)] = s;
                mod.startCameras(slot);
                mod.saveSessions();
                output.success(
                    "{}: recording from a camera at ({}, {}, {}) (radius {} chunks, {}×{} chunk {})",
                    p.name,
                    p.x,
                    p.y,
                    p.z,
                    s.radius,
                    2 * s.radius + 1,
                    2 * s.radius + 1,
                    "square"
                );
            });

        // /beous player <player>: follow a player from their next login (or arrival from another server)
        cmd.overload<NameParam>().text("player").required("name").execute(
            [&mod](CommandOrigin const&, CommandOutput& output, NameParam const& p) {
                if (p.name.empty() || p.name.size() > 32) {
                    output.error("Invalid name");
                    return;
                }
                std::lock_guard lock(mod.mMutex);
                for (auto& [k, c] : mod.mConns)
                    if (c.recording && !c.group && lower(c.recording->player()) == lower(p.name)) {
                        output.error("{} is already recording", p.name);
                        return;
                    }
                mod.mArmed[lower(p.name)] = p.name;
                mod.updateActive();
                output.success("{} will be recorded from their next join on this server (transfers included)", p.name);
            }
        );

        // /beous stop <name|all>
        cmd.overload<NameParam>().text("stop").required("name").execute(
            [&mod](CommandOrigin const&, CommandOutput& output, NameParam const& p) {
                bool all  = lower(p.name) == "all";
                int  done = 0;
                for (auto it = mod.mSessions.begin(); it != mod.mSessions.end();) {
                    if (!all && it->first != lower(p.name)) {
                        ++it;
                        continue;
                    }
                    mod.stopCameras(it->second, {});
                    output.success("{}: recording saved ({} files)", it->second.name, it->second.files.size());
                    it = mod.mSessions.erase(it);
                    ++done;
                }
                if (done) mod.saveSessions();
                std::vector<std::shared_ptr<Recording>> follows;
                {
                    std::lock_guard lock(mod.mMutex);
                    for (auto it = mod.mArmed.begin(); it != mod.mArmed.end();) {
                        if ((all || it->first == lower(p.name)) && !mod.mCamNames.contains(it->first)) {
                            output.success("Cancelled the follow recording of {}", it->second);
                            it = mod.mArmed.erase(it);
                            ++done;
                        } else ++it;
                    }
                    for (auto it = mod.mConns.begin(); it != mod.mConns.end();) {
                        auto& c = it->second;
                        if (c.recording && !c.group && (all || lower(c.recording->player()) == lower(p.name))) {
                            follows.push_back(c.recording);
                            it = mod.mConns.erase(it);
                        } else ++it;
                    }
                    mod.updateActive();
                }
                for (auto& rec : follows) {
                    rec->finish({});
                    output.success("Follow recording saved: {}", rec->path().filename().string());
                    ++done;
                }
                if (!done) output.error("{} is not being recorded", p.name);
            }
        );

        // /beous title <name> <title>
        cmd.overload<TitleParam>().text("title").required("name").required("title").execute(
            [&mod](CommandOrigin const&, CommandOutput& output, TitleParam const& p) {
                auto it = mod.mSessions.find(lower(p.name));
                if (it == mod.mSessions.end()) {
                    output.error("{} is not being recorded", p.name);
                    return;
                }
                it->second.title = p.title.substr(0, 64);
                if (it->second.group) {
                    it->second.group->title = it->second.title;
                    if (auto rec = it->second.group->rec)
                        rec->event(Clock::now(), nlohmann::json{{"e", "title"}, {"title", it->second.title}});
                }
                mod.saveSessions();
                output.success("{}: title set to \"{}\"", p.name, it->second.title);
            }
        );

        // /beous convert [name]: ask a converter watching the records folder for the newest part
        auto convert = [&mod](CommandOrigin const& origin, CommandOutput& output, std::string const& name) {

                std::vector<std::filesystem::path> files;
                std::error_code                    ec;
                for (auto& e : std::filesystem::directory_iterator(mod.mDir, ec))
                    if (e.path().extension() == ".brec"
                        && (name.empty() || lower(e.path().filename().string()).rfind(lower(name) + "-", 0) == 0))
                        files.push_back(e.path());
                std::erase_if(files, [&](auto const& f) {
                    for (auto& [k, s] : mod.mSessions)
                        if (s.group && s.group->rec && s.group->rec->path().filename() == f.filename()) return true;
                    return false;
                });
                if (files.empty()) {
                    output.error("No recording to convert (stop it first)");
                    return;
                }
                auto newest = *std::max_element(files.begin(), files.end(), [](auto const& a, auto const& b) {
                    std::error_code e1;
                    return std::filesystem::last_write_time(a, e1) < std::filesystem::last_write_time(b, e1);
                });
                auto dir = mod.mDir / ".convert" / "requests";
                std::filesystem::create_directories(dir, ec);
                // request file name: <13-digit ms>-<8 hex>
                auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::system_clock::now().time_since_epoch()
                )
                              .count();
                char hexId[9];
                std::snprintf(hexId, sizeof(hexId), "%08x", static_cast<unsigned>(std::random_device{}()));
                auto id = std::to_string(ms) + "-" + hexId;
                std::ofstream(dir / (id + ".json")) << nlohmann::json{
                    {"version",   1                                },
                    {"recording", newest.filename().string()       },
                    {"name",      newest.stem().string()           },
                    {"by",        origin.getName()                 }
                }.dump();
                output.success("Conversion requested: {} (if a converter is running, it writes the zip when done)", newest.filename().string());
        };
        cmd.overload().text("convert").execute([convert](CommandOrigin const& origin, CommandOutput& output) {
            convert(origin, output, {});
        });
        cmd.overload<NameParam>().text("convert").required("name").execute(
            [convert](CommandOrigin const& origin, CommandOutput& output, NameParam const& p) { convert(origin, output, p.name); }
        );

        // /beous list
        cmd.overload().text("list").execute([&mod](CommandOrigin const&, CommandOutput& output) {
            int n = 0;
            for (auto& [k, s] : mod.mSessions) {
                ++n;
                auto rec = s.group ? s.group->rec : nullptr;
                output.success(
                    "{} ({}, title \"{}\"): part {}, {} min, {:.1f} MB, {} saved",
                    s.name,
                    s.kind == "grid" ? "grid" : "cam",
                    s.title,
                    s.part,
                    rec ? rec->elapsedMs() / 60000 : 0,
                    rec ? rec->written() / 1048576.0 : 0.0,
                    s.files.size()
                );
            }
            {
                std::lock_guard lock(mod.mCamMutex);
                for (auto& c : mod.mCams) {
                    int granted = c.client->grantedRadius.load();
                    output.success(
                        "  camera {}: {} (view distance {}{})",
                        c.client->name(),
                        c.placed ? "recording" : c.client->spawned() ? "waiting for placement" : "connecting",
                        granted,
                        granted && granted < c.client->chunkRadius ? ", too small" : ""
                    );
                }
            }
            std::lock_guard lock(mod.mMutex);
            for (auto& [k, c] : mod.mConns)
                if (c.recording && !c.group) {
                    ++n;
                    output.success(
                        "follow: {} ({} min, {:.1f} MB)",
                        c.recording->player(),
                        c.recording->elapsedMs() / 60000,
                        c.recording->written() / 1048576.0
                    );
                }
            for (auto& [k, name] : mod.mArmed)
                if (!mod.mCamNames.contains(k)) {
                    ++n;
                    output.success("follow queued: {} (from their next join)", name);
                }
            if (!n) output.success("No recordings");
            // the converter's state (it writes it next to the recordings)
            try {
                auto file = mod.mDir / ".convert" / "status.json";
                if (std::filesystem::exists(file)) {
                    std::ifstream in(file);
                    auto          st  = nlohmann::json::parse(in);
                    auto          age = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::system_clock::now().time_since_epoch()
                               )
                                   .count()
                              - st.value("at", 0LL);
                    if (age > 120000) output.success("converter: seems stopped (last report {} min ago)", age / 60000);
                    else {
                        auto conv = st.value("converting", nlohmann::json());
                        output.success(
                            "converter: {}, {} queued{}",
                            conv.is_object() ? "converting " + conv.value("recording", std::string()) : std::string("idle"),
                            st.value("queue", nlohmann::json::array()).size(),
                            st.value("problem", nlohmann::json()).is_string() ? ", " + st["problem"].get<std::string>() : std::string()
                        );
                    }
                }
            } catch (...) {}
        });
    }
};

void BeousMod::registerCommand() { Commands::registerAll(*this); }

} // namespace beous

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
    std::string replacement;
    if (mod.hasCams()) {
        switch (mod.hideCameras(id.getHash(), packet, data, replacement)) {
        case 1:
            return; // about a virtual camera, to a real player: never sent
        case 2: {
            if (mod.active() && mod.onSend(id, packet, replacement)) return;
            origin(id, packet, replacement);
            return;
        }
        default:
            break;
        }
    }
    // An answer to our own terrain request is recorded only: the client never asked for it.
    if (mod.active() && mod.onSend(id, packet, data)) return;
    origin(id, packet, data);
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
    if (beous::BeousMod::getInstance().hasCams() && requestedRadius > this->mMaxChunkRadius) {
        // the cameras' names start with "Cam_" and they have no XUID (an Xbox gamertag cannot contain "_")
        if (this->getRealName().starts_with("Cam_") && this->getXuid().empty())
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

bool BeousMod::enable() {
    readConfig();
    loadSessions();
    static bool hooked = false; // the hooks stay for the life of the process (see disable)
    if (!hooked) {
        BeousSendHook::hook();
        BeousReceiveHook::hook();
        BeousAuthInputHook::hook();
        BeousDisconnectHook::hook();
        BeousEntityBroadcastHook::hook();
        BeousPositionBroadcastHook::hook();
        BeousPlayerCountHook::hook();
        BeousCameraRadiusHook::hook();
        BeousSquareViewHook::hook();
        hooked = true;
    }
    auto& bus = ll::event::EventBus::getInstance();
    mConnect  = bus.emplaceListener<ll::event::PlayerConnectEvent>([this](ll::event::PlayerConnectEvent& e) {
        if (active()) onConnect(e.networkIdentifier(), e.self().getRealName(), e.self().getRuntimeID().rawID);
    });
    mTick     = bus.emplaceListener<ll::event::ServerLevelTickEvent>([this](ll::event::ServerLevelTickEvent&) {
        onTick(); // also with nothing recorded: sessions are restored and parts rotated here
    });
    mStopping = bus.emplaceListener<ll::event::ServerStoppingEvent>([this](ll::event::ServerStoppingEvent&) {
        stopAll({});
    });
    registerCommand();
    getSelf().getLogger().info("Running as server {}. Recordings go to: {}", mServer, mDir.string());
    return true;
}

bool BeousMod::disable() {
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
