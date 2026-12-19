// Finished recordings, packed with Zstandard.

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <thread>

namespace beous {

struct CompressResult {
    enum class State {
        done,
        skipped, // nothing to do, or not now: it has no valid END, is in use, or is marked to be kept
        stopped,
        failed
    };
    State         state = State::skipped;
    std::string   problem; // failed: why
    std::uint64_t before = 0, after = 0;
};

// Packs "<name>.brec" into "<name>.brec.zst" (one Zstandard frame with its size and a checksum, as old as the original),
// unpacks that again and compares it with the original byte by byte, and only then deletes the original. Whatever goes
// wrong before that leaves the original as it was. keepFree: disk space it must leave.
[[nodiscard]] CompressResult
compressRecording(std::filesystem::path const& file, std::uint64_t keepFree, std::atomic<bool> const& stop);

// Config "compress": packs what is finished in the folder, one file after another, in a thread of its own that gives
// way to the server. Recordings with a conversion request waiting are left for the converter.
class Compressor {
public:
    using Log = std::function<void(bool problem, std::string const& message)>; // called from the thread

    ~Compressor() { stop(); }
    void start(std::filesystem::path const& dir, std::uint64_t keepFree, Log log); // one pass; nothing while one runs
    void stop();
    [[nodiscard]] bool running() const { return mRunning.load(); }

private:
    void pass(std::filesystem::path const& dir, std::uint64_t keepFree, Log const& log);

    std::map<std::filesystem::path, std::chrono::steady_clock::time_point> mRetry; // the thread's: failed, not before
    std::atomic<bool>                                                      mStop{false}, mRunning{false};
    std::thread                                                            mThread;
};

} // namespace beous
