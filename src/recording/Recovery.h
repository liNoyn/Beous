// Recordings a crash or a failed write left without their end.

#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace beous {

// What a .brec file holds, up to the last record that can be trusted.
struct BrecScan {
    bool          valid    = false; // a BREC1 header
    bool          finished = false; // it has its END record: nothing to recover
    std::uint64_t size     = 0;     // the file
    std::uint64_t good     = 0;     // bytes up to the end of the last whole record
    std::uint64_t records  = 0;     // PACKET and EVENT
    std::uint32_t lastMs   = 0;
};

// Reads record by record; lengths are checked against the file before anything is read. `stop`: give up.
[[nodiscard]] BrecScan scanBrec(std::filesystem::path const& file, std::atomic<bool> const& stop);

// Once per start, in a thread of its own: every file in the folder that ends without an END record is copied, up to
// its last whole record, to "<name>-recovered.brec" with an END that says so ("limit": "recovered"). The original is
// never changed. Files that something is still writing are left alone, and a file is tried once (a note is kept in
// ".recovered"), so a copy that was deleted does not come back.
class Recovery {
public:
    using Log = std::function<void(bool problem, std::string const& message)>; // called from the thread

    ~Recovery() { stop(); }
    // Looks for files now (before anything is recorded) and returns. keepFree: disk space a copy must leave.
    void start(std::filesystem::path const& dir, std::uint64_t keepFree, Log log);
    void stop();

private:
    void recover(std::filesystem::path const& file);

    std::filesystem::path mDir;
    std::uint64_t         mKeepFree = 0;
    Log                   mLog;
    std::atomic<bool>     mStop{false};
    std::thread           mThread;
};

} // namespace beous
