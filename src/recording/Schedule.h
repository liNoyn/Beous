// Recordings that start and stop by the clock (config "schedules").

#pragma once

#include <ctime>
#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace beous {

struct Schedule {
    std::string name, kind;                // as /beous grid and /beous cam
    int         dim = 0;
    float       x = 0, y = 0, z = 0;       // cam
    int         radius = 8;                // cam, chunks
    int         x1 = 0, z1 = 0, x2 = 0, z2 = 0; // grid, blocks
    unsigned    days  = 0x7f;              // bit 0: Sunday. The day a recording starts on
    int         start = 0, stop = 0;       // minutes after midnight, local time; stop before start: on the next day
    int         emptyMinutes = 0;          // stop after so long without players, start again with the next (0: off)
};

// An entry that cannot be used is left out, and `warn` says why.
[[nodiscard]] std::vector<Schedule> readSchedules(nlohmann::json const& list, std::function<void(std::string const&)> const& warn);

// The day ("2026-12-18") the recording that should be running at `now` started on, empty: none should. Only the clock
// counts, not what was running before: a clock that is set, a restart and midnight need nothing of their own.
[[nodiscard]] std::string scheduledDay(Schedule const& s, std::tm const& now);

} // namespace beous
