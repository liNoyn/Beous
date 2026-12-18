// How long something took, over the last minute of ticks.

#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <vector>

namespace beous {

class Meter { // main thread only
public:
    struct Summary {
        double mean = 0, p95 = 0, p99 = 0, max = 0; // ms
    };
    void add(std::chrono::steady_clock::duration d) {
        mValues[mNext] = std::chrono::duration<float, std::milli>(d).count();
        mNext          = (mNext + 1) % mValues.size();
        mCount         = std::min(mCount + 1, mValues.size());
    }
    [[nodiscard]] Summary summary() const {
        Summary s;
        if (!mCount) return s;
        std::vector<float> v(mValues.begin(), mValues.begin() + static_cast<std::ptrdiff_t>(mCount));
        std::sort(v.begin(), v.end());
        auto at = [&](double part) { return static_cast<double>(v[std::min(mCount - 1, static_cast<std::size_t>(part * static_cast<double>(mCount)))]); };
        for (auto x : v) s.mean += x;
        s.mean /= static_cast<double>(mCount);
        s.p95   = at(0.95);
        s.p99   = at(0.99);
        s.max   = v.back();
        return s;
    }

private:
    std::array<float, 1200> mValues{};
    std::size_t             mNext = 0, mCount = 0;
};

} // namespace beous
