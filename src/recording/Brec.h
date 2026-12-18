// The BREC1 format as a reader sees it: what a file holds, how far it can be trusted, and how it ended.

#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace beous {

constexpr std::uint32_t kMaxBrecHeader = 1u << 20; // the limits converters have
constexpr std::uint32_t kMaxBrecRecord = 64u << 20;

struct BrecEnd {
    std::uint64_t offered = 0; // PACKET and EVENT records, and those announced missing by GAP
    std::uint64_t dropped = 0; // announced missing by GAP
    std::string   limit;       // the file ended early but whole: why
    std::string   stop;        // writing failed
};

// The body of an END record. None: not an object, a field missing or of the wrong type, more dropped than offered.
[[nodiscard]] std::optional<BrecEnd> parseBrecEnd(std::string_view body);
// A whole END record.
[[nodiscard]] std::string makeBrecEnd(std::uint32_t ms, BrecEnd const& end);

// Whether the last bytes of the file are a valid END without "stop". Reads only the end of the file: it finds files
// that were cut off, and says nothing about what comes before END (scanBrec does). None: the file cannot be read.
[[nodiscard]] std::optional<bool> endsWithBrecEnd(std::filesystem::path const& file);

// What a .brec file holds, up to the last record that can be trusted.
struct BrecScan {
    enum class State {
        unreadable,  // opening or reading failed: nothing is known about the rest
        stopped,     // the caller gave up
        notBrec,     // no BREC1 header
        complete,    // whole, END says everything is in it
        limited,     // whole, END says it was ended early ("limit")
        writeFailed, // END says that writing failed ("stop")
        cut,         // the file ends before its END
        damaged      // something that is not a record, an END that does not match the records, data after END
    };
    State         state   = State::unreadable;
    std::uint64_t size    = 0; // the file
    std::uint64_t good    = 0; // bytes up to the end of the last whole record before END
    std::uint64_t records = 0; // PACKET and EVENT
    std::uint64_t lost    = 0; // announced missing by GAP
    std::uint32_t lastMs  = 0;
    std::string   problem; // where and why it stopped being readable

    [[nodiscard]] bool finished() const { return state == State::complete || state == State::limited; }
    // Records are there, and a copy of them with a new END would be a valid file.
    [[nodiscard]] bool recoverable() const {
        return records && (state == State::writeFailed || state == State::cut || state == State::damaged);
    }
};

// Reads record by record. Lengths are checked against the file before anything is read; packets' contents are not read.
[[nodiscard]] BrecScan scanBrec(std::filesystem::path const& file, std::atomic<bool> const& stop);

} // namespace beous
