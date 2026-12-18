// When a recording goes on in a new part, and how soon it tries again after one that ended by itself. Plain numbers in
// and out, so that they can be tested without a server or waiting 45 days.

#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace beous {

// Record times are 32-bit milliseconds (49.7 days). grid and cam sessions start a new part after kMaxPart; a file
// that cannot be split (a follow recording) ends a day later.
constexpr auto kMaxPart = std::chrono::hours(45 * 24);
constexpr auto kMaxFile = kMaxPart + std::chrono::hours(24);
static_assert(kMaxFile < std::chrono::milliseconds(0xffffffffLL));

// rotateMinutes 0: only before the times run out.
constexpr bool partIsOld(std::uint64_t elapsedMs, int rotateMinutes) {
    auto most = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(kMaxPart).count());
    return elapsedMs >= (rotateMinutes > 0 ? std::min(most, static_cast<std::uint64_t>(rotateMinutes) * 60000) : most);
}

// At 90% of the size at which the file would end by itself (0: none).
constexpr bool partIsLarge(std::uint64_t written, std::uint64_t limit) { return limit && written >= limit / 10 * 9; }

// A part that ended by itself (a limit, a write error, a camera gone). Every new part starts with a login and the
// whole terrain, so where parts keep ending the next one waits: 10 s, doubling up to 5 minutes.
struct Retry {
    static constexpr auto kShort   = std::chrono::minutes(1);  // a part that says nothing about whether recording works
    static constexpr auto kSettled = std::chrono::minutes(10); // what went wrong before is over

    int failures = 0;

    // bad: it could not be written, or the disk did not keep up. Returns how long to wait, 0: start again at once.
    std::chrono::seconds ended(std::chrono::steady_clock::duration lasted, bool bad) {
        if (lasted >= kSettled) failures = 0;
        if (lasted < kShort || bad) ++failures;
        else failures = 0;
        return std::chrono::seconds(failures ? std::min(10 << std::min(failures - 1, 5), 300) : 0);
    }
};

} // namespace beous
