#include "storage/Storage.h"

#include <algorithm>
#include <system_error>
#include <tuple>

#include <windows.h>

#include "recording/Brec.h"

namespace beous {

namespace fs = std::filesystem;

bool isCompressed(fs::path const& file) { return file.extension() == L".zst" && file.stem().extension() == L".brec"; }

bool isKept(fs::path const& file) {
    auto marked = [](fs::path f) {
        std::error_code ec;
        f += L".keep";
        return fs::exists(f, ec) || ec; // not known: kept
    };
    return marked(file) || (isCompressed(file) && marked(fs::path(file).replace_extension()));
}

std::vector<StoredFile> listRecordings(fs::path const& dir) {
    std::vector<StoredFile> files;
    std::error_code         ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e;
        if ((it->path().extension() != L".brec" && !isCompressed(it->path())) || !it->is_regular_file(e)) continue;
        StoredFile f{it->path(), fs::file_size(it->path(), e), {}, false};
        if (e) continue;
        f.time = fs::last_write_time(f.path, e);
        if (e) continue;
        f.kept = isKept(f.path);
        files.push_back(std::move(f));
    }
    std::sort(files.begin(), files.end(), [](auto const& a, auto const& b) { return std::tie(a.time, a.path) < std::tie(b.time, b.path); });
    return files;
}

std::vector<StoredFile> planCleanup(std::vector<StoredFile> const& files, StorageRules const& rules, fs::file_time_type now) {
    std::vector<StoredFile> plan;
    if (!rules.any()) return plan;
    std::uint64_t total = 0;
    for (auto& f : files) total += f.size;
    for (auto& f : files) { // oldest first
        bool old  = rules.keepDays > 0 && now - f.time > std::chrono::hours(24) * rules.keepDays;
        bool many = rules.maxBytes && total > rules.maxBytes;
        if (!old && !many) continue;
        if (f.kept || now - f.time < std::chrono::hours(24)) continue;
        if (auto ends = endsWithBrecEnd(f.path); !isCompressed(f.path) && (!ends || !*ends)) continue;
        total -= f.size;
        plan.push_back(f);
    }
    return plan;
}

bool removeRecording(StoredFile const& file) {
    if (isKept(file.path)) return false;
    // Opened for nobody else: a converter reading it, or a server writing it, keeps it.
    auto h = CreateFileW(file.path.c_str(), GENERIC_READ | DELETE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::error_code ec;
    LARGE_INTEGER   size{};
    bool            same = GetFileSizeEx(h, &size) && static_cast<std::uint64_t>(size.QuadPart) == file.size
             && fs::last_write_time(file.path, ec) == file.time && !ec;
    FILE_DISPOSITION_INFO gone{TRUE};
    bool                  done = same && SetFileInformationByHandle(h, FileDispositionInfo, &gone, sizeof(gone));
    CloseHandle(h);
    return done;
}

} // namespace beous
