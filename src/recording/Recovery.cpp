#include "recording/Recovery.h"

#include <algorithm>
#include <fstream>
#include <string_view>
#include <system_error>
#include <utility>

#include <nlohmann/json.hpp>

#include <windows.h>

#include "recording/Packets.h"

namespace beous {

namespace {

namespace fs = std::filesystem;

constexpr std::uint32_t kMaxHeader = 1u << 20; // the limits converters have
constexpr std::uint32_t kMaxRecord = 64u << 20;

std::uint32_t be32(unsigned char const* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16)
         | (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
}

// Nobody has the file open for writing (another server may record into the same folder).
bool idle(fs::path const& file) {
    auto h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

std::string mib(std::uint64_t bytes) {
    auto tenths = bytes * 10 / (1u << 20);
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + " MiB";
}

// u8string: string() throws for a name the system's code page does not have.
std::string nameOf(fs::path const& file) {
    auto u = file.filename().u8string();
    return {u.begin(), u.end()};
}

} // namespace

BrecScan scanBrec(fs::path const& file, std::atomic<bool> const& stop) {
    BrecScan        s;
    std::error_code ec;
    s.size = fs::file_size(file, ec);
    if (ec) return s;
    std::ifstream in(file, std::ios::binary);
    unsigned char h[10];
    if (!in.read(reinterpret_cast<char*>(h), 10) || std::string_view(reinterpret_cast<char*>(h), 6) != "BREC1\n") return s;
    auto length = be32(h + 6);
    if (length > kMaxHeader || 10ull + length > s.size) return s;
    std::string header(length, '\0');
    if (!in.read(header.data(), length) || !nlohmann::json::accept(header)) return s;
    s.valid = true;
    s.good  = 10ull + length;
    while (!stop && s.good + 9 <= s.size) {
        if (!in.read(reinterpret_cast<char*>(h), 9)) break;
        auto ms   = be32(h + 1);
        auto body = be32(h + 5);
        if (body > kMaxRecord || s.good + 9 + body > s.size || ms < s.lastMs) break;
        if (h[0] == 4) {
            s.finished = true;
            return s;
        }
        if (h[0] != 1 && h[0] != 2) break; // Beous writes nothing else
        if (h[0] == 2) {
            std::string event(body, '\0');
            if (!in.read(event.data(), body) || !nlohmann::json::accept(event)) break;
        } else if (body == 0 || !in.seekg(body, std::ios::cur)) break;
        s.good += 9ull + body;
        s.lastMs = ms;
        ++s.records;
    }
    return s;
}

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
        if (it->path().extension() == L".brec" && it->is_regular_file(ignored)
            && !it->path().filename().wstring().ends_with(L"-recovered.brec"))
            files.push_back(it->path());
    }
    if (files.empty()) return;
    std::sort(files.begin(), files.end());
    mThread = std::thread([this, files = std::move(files)] {
        SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN); // after the server's own disk and CPU use
        for (auto& file : files) {
            if (mStop) return;
            try {
                recover(file);
            } catch (std::exception const& e) {
                mLog(true, "Cannot recover " + nameOf(file) + ": " + e.what());
            }
        }
    });
}

void Recovery::stop() {
    mStop = true;
    if (mThread.joinable()) mThread.join();
}

void Recovery::recover(fs::path const& file) {
    std::error_code ec;
    auto            note = mDir / ".recovered" / file.filename();
    note += L".json";
    if (fs::exists(note, ec)) return;
    // A finished file ends with a small END record. Seen from its end, without reading the whole file.
    {
        std::ifstream in(file, std::ios::binary | std::ios::ate);
        auto          size = static_cast<std::uint64_t>(std::max<std::streamoff>(in.tellg(), 0));
        std::string   tail(static_cast<std::size_t>(std::min<std::uint64_t>(size, 1024)), '\0');
        in.seekg(static_cast<std::streamoff>(size - tail.size()));
        if (!in.read(tail.data(), static_cast<std::streamsize>(tail.size()))) return;
        if (auto at = tail.rfind("{\"dropped\":"); at != std::string::npos && at >= 9 && tail[at - 9] == 4
            && be32(reinterpret_cast<unsigned char const*>(tail.data()) + at - 4) == tail.size() - at)
            return;
    }
    if (!idle(file)) return;
    auto s = scanBrec(file, mStop);
    if (mStop || s.finished) return;
    auto name = nameOf(file);
    auto keep = [&](nlohmann::json j) {
        fs::create_directories(note.parent_path());
        std::ofstream(note) << j.dump(2);
    };
    if (!s.valid || s.records == 0) {
        mLog(true, name + " has no end and nothing in it that can be recovered");
        keep({{"records", 0}, {"size", s.size}});
        return;
    }
    auto target = file, part = file;
    target.replace_filename(file.stem().wstring() + L"-recovered.brec");
    part.replace_filename(file.stem().wstring() + L"-recovered.part");
    if (fs::exists(target, ec)) return; // never over a file that is there
    auto space = fs::space(mDir, ec);
    if (ec || space.available < s.good + mKeepFree) { // tried again at the next start
        mLog(true, name + " was cut off, but there is not enough disk space to recover it (" + mib(s.good) + " needed)");
        return;
    }
    std::string end;
    {
        auto body = nlohmann::json{{"offered", s.records}, {"dropped", 0}, {"limit", "recovered"}}.dump();
        end.push_back(4);
        putBE32(end, s.lastMs);
        putBE32(end, static_cast<std::uint32_t>(body.size()));
        end += body;
    }
    bool ok = false;
    {
        std::ifstream in(file, std::ios::binary);
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        std::string   block(1u << 20, '\0');
        auto          left = s.good;
        while (left && in && out && !mStop) {
            auto n = static_cast<std::streamsize>(std::min<std::uint64_t>(left, block.size()));
            if (!in.read(block.data(), n)) break;
            out.write(block.data(), n);
            left -= static_cast<std::uint64_t>(n);
        }
        out.write(end.data(), static_cast<std::streamsize>(end.size()));
        out.close();
        ok = left == 0 && !out.fail();
    }
    if (ok) fs::rename(part, target, ec), ok = !ec;
    if (!ok) {
        fs::remove(part, ec);
        if (!mStop) mLog(true, "Cannot recover " + name + ": copying it failed");
        return;
    }
    // As old as the original: /beous convert takes the newest file.
    if (auto time = fs::last_write_time(file, ec); !ec) fs::last_write_time(target, time, ec);
    keep({{"records", s.records}, {"lastMs", s.lastMs}, {"recovered", s.good}, {"size", s.size}, {"file", nameOf(target)}});
    mLog(false, name + " was cut off (a crash, or a failed write): recovered " + std::to_string(s.records) + " records, "
                    + std::to_string(s.lastMs / 1000) + " s, as " + nameOf(target)
                    + (s.size > s.good ? ". " + std::to_string(s.size - s.good) + " bytes at its end could not be used" : "")
                    + ". The original is unchanged");
}

} // namespace beous
