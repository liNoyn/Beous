#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "mc/network/packet/SubChunkPacket.h"

#include "mod/Common.h"
#include "recording/Packets.h"

namespace beous {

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

} // namespace beous
