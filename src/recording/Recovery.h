// Recordings a crash or a failed write left without their end.

#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>

#include "recording/Brec.h"

namespace beous {

// Once per start, in a thread of its own: every file in the folder that does not end with a valid END is copied, up to
// its last whole record, to "<name>-recovered.brec" with an END that says so ("limit": "recovered"). The copy gets its
// name only after it was read back. The original is never changed. Files that something is still writing are left
// alone, and a file is tried once (a note is kept in ".recovered"), so a copy that was deleted does not come back.
class Recovery {
public:
    using Log = std::function<void(bool problem, std::string const& message)>; // called from the thread

    ~Recovery() { stop(); }
    // Looks for files now (before anything is recorded) and returns. keepFree: disk space a copy must leave.
    void start(std::filesystem::path const& dir, std::uint64_t keepFree, Log log);
    void stop();
    [[nodiscard]] bool running() const { return mRunning.load(); }

private:
    void recover(std::filesystem::path const& file);

    std::filesystem::path mDir;
    std::uint64_t         mKeepFree = 0;
    Log                   mLog;
    std::atomic<bool>     mStop{false};
    std::atomic<bool>     mRunning{false};
    std::thread           mThread;
};

} // namespace beous
