#include "recording/Recovery.h"

#include <algorithm>
#include <fstream>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include <windows.h>

#include "mod/Common.h"

namespace beous {

namespace {

namespace fs = std::filesystem;

struct File {
    HANDLE h = INVALID_HANDLE_VALUE;
    File(fs::path const& path, DWORD access, DWORD share, DWORD how)
    : h(CreateFileW(path.c_str(), access, share, nullptr, how, FILE_ATTRIBUTE_NORMAL, nullptr)) {}
    File(File const&)            = delete;
    File& operator=(File const&) = delete;
    ~File() { close(); }
    void close() {
        if (*this) CloseHandle(std::exchange(h, INVALID_HANDLE_VALUE));
    }
    explicit operator bool() const { return h != INVALID_HANDLE_VALUE; }
    bool write(std::string_view d) const {
        DWORD n = 0;
        return WriteFile(h, d.data(), static_cast<DWORD>(d.size()), &n, nullptr) && n == d.size();
    }
};

std::string mib(std::uint64_t bytes) {
    auto tenths = bytes / (1u << 20) * 10 + bytes % (1u << 20) * 10 / (1u << 20);
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + " MiB";
}

constexpr std::wstring_view kCopy = L"-recovered.brec", kPart = L"-recovered.part";

} // namespace

void Recovery::start(fs::path const& dir, std::uint64_t keepFree, Log log) {
    stop();
    mDir      = dir;
    mKeepFree = keepFree;
    mLog      = std::move(log);
    mStop     = false;
    std::vector<fs::path> files;
    std::error_code       ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code ignored;
        if (!it->is_regular_file(ignored)) continue;
        auto name = it->path().filename().wstring();
        // A copy that was interrupted. One that another server is writing cannot be deleted.
        if (name.ends_with(kPart)) fs::remove(it->path(), ignored);
        else if (it->path().extension() == L".brec" && !name.ends_with(kCopy)) files.push_back(it->path());
    }
    if (files.empty()) return;
    std::sort(files.begin(), files.end());
    mRunning = true;
    mThread  = std::thread([this, files = std::move(files)] {
        SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN); // after the server's own disk and CPU use
        for (auto& file : files) {
            if (mStop) break;
            try {
                recover(file);
            } catch (std::exception const& e) {
                mLog(true, "Cannot recover " + utf8(file.filename()) + ": " + e.what());
            }
        }
        mRunning = false;
    });
}

void Recovery::stop() {
    mStop = true;
    if (mThread.joinable()) mThread.join();
}

void Recovery::recover(fs::path const& file) {
    auto name = utf8(file.filename());
    auto ends = endsWithBrecEnd(file);
    if (ends && *ends) return;
    std::error_code ec;
    auto            note = mDir / ".recovered" / file.filename();
    note += L".json";
    if (fs::exists(note, ec)) {
        std::ifstream in(note, std::ios::binary);
        auto          j = nlohmann::json::parse(in, nullptr, false);
        // Another file by the same name is a new one. A note that cannot be read still counts.
        if (!j.is_object() || !j.contains("size") || j["size"] == fs::file_size(file, ec)) return;
    }
    auto target = file, part = file;
    target.replace_filename(file.stem().wstring() + std::wstring(kCopy));
    part.replace_filename(file.stem().wstring() + std::wstring(kPart));
    if (fs::exists(target, ec)) return; // never over a file that is there
    // Held to the end: nobody has the file open for writing (another server may record into the same folder), and
    // nobody can open it for writing or delete it meanwhile.
    File hold(file, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING);
    if (!hold) return;
    auto s = scanBrec(file, mStop);
    if (mStop || s.finished()) return;
    if (s.state == BrecScan::State::unreadable) { // tried again at the next start
        mLog(true, "Cannot read " + name + " to recover it (" + s.problem + ")");
        return;
    }
    auto keep = [&](nlohmann::json j) {
        fs::create_directories(note.parent_path());
        j["size"] = s.size, j["why"] = s.problem;
        std::ofstream(note, std::ios::binary) << j.dump(2);
    };
    if (!s.recoverable()) {
        mLog(true, name + " has no end and nothing in it that can be recovered (" + s.problem + ")");
        keep({{"records", 0}});
        return;
    }
    auto end   = makeBrecEnd(s.lastMs, {s.records + s.lost, s.lost, "recovered", {}});
    auto space = fs::space(mDir, ec);
    if (ec || space.available < mKeepFree || space.available - mKeepFree < s.good + end.size()) { // tried again at the next start
        mLog(true, name + " was cut off, but there is not enough disk space to recover it (" + mib(s.good) + " needed)");
        return;
    }
    char const* failed = nullptr;
    {
        std::ifstream in(file, std::ios::binary);
        File          out(part, GENERIC_WRITE, 0, CREATE_ALWAYS);
        std::string   block(1u << 20, '\0');
        auto          left = s.good;
        if (!out) return; // another server is making the same copy
        while (left && !failed && !mStop) {
            auto n = static_cast<std::size_t>(std::min<std::uint64_t>(left, block.size()));
            if (!in.read(block.data(), static_cast<std::streamsize>(n))) failed = "reading the original failed";
            else if (!out.write(std::string_view(block).substr(0, n))) failed = "writing the copy failed";
            left -= n;
        }
        if (!failed && !mStop && (!out.write(end) || !FlushFileBuffers(out.h))) failed = "writing the copy failed";
    }
    if (!failed && !mStop) {
        auto copy = scanBrec(part, mStop);
        if (!mStop && (copy.state != BrecScan::State::limited || copy.records != s.records || copy.good != s.good))
            failed = "the copy is not valid";
    }
    // As old as the original: /beous convert takes the newest file.
    if (auto time = fs::last_write_time(file, ec); !ec) fs::last_write_time(part, time, ec);
    // Unlike fs::rename, this never replaces a file.
    if (!failed && !mStop && !MoveFileExW(part.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) failed = "naming the copy failed";
    if (failed || mStop) {
        fs::remove(part, ec);
        if (failed) mLog(true, "Cannot recover " + name + ": " + failed);
        return;
    }
    keep({{"records", s.records}, {"lastMs", s.lastMs}, {"recovered", s.good}, {"file", utf8(target.filename())}});
    mLog(false, name + " was cut off (" + s.problem + "): recovered " + std::to_string(s.records) + " records, "
                    + std::to_string(s.lastMs / 1000) + " s, as " + utf8(target.filename())
                    + (s.size > s.good ? ". " + std::to_string(s.size - s.good) + " bytes at its end could not be used" : "")
                    + ". The original is unchanged");
}

} // namespace beous
