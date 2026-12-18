// The memory all recordings together may use for records that are waiting to be written.

#pragma once

#include <atomic>
#include <cstdint>

namespace beous {

// Counts the records' bytes, from being queued until the write returned (the one being written included), not what the
// containers and the allocator add. Never above the limit, also with several threads reserving at once.
class QueueBudget {
public:
    // One recording may hold at most this many times what is left for the others. So a slow file ends before it has
    // everything (at 7/8 when it is alone), and the others go on.
    static constexpr std::uint64_t kShare = 7;

    std::atomic<std::uint64_t> limit{0}; // 0: none

    // own: what the recording already holds. False: no room, nothing was reserved.
    [[nodiscard]] bool reserve(std::uint64_t own, std::uint64_t size) {
        auto used = mUsed.load();
        for (;;) {
            if (size > ~0ull - used) return false;
            if (auto max = limit.load()) {
                if (used > max || size > max - used) return false;
                if ((own + size) / kShare > max - used - size) return false;
            }
            if (!mUsed.compare_exchange_weak(used, used + size)) continue;
            auto now = used + size;
            for (auto peak = mPeak.load(); peak < now && !mPeak.compare_exchange_weak(peak, now);) {}
            return true;
        }
    }
    void release(std::uint64_t size) { mUsed -= size; }

    [[nodiscard]] std::uint64_t used() const { return mUsed.load(); }
    [[nodiscard]] std::uint64_t peak() const { return mPeak.load(); } // since the server started

private:
    std::atomic<std::uint64_t> mUsed{0}, mPeak{0};
};

inline QueueBudget gQueueBudget; // config maxTotalQueueMiB

} // namespace beous
