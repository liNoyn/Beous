// How much the recordings take, and which ones the configured limits would remove.

#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace beous {

struct StorageRules {
    int           keepDays = 0; // 0: however old
    std::uint64_t maxBytes = 0; // 0: however much
    [[nodiscard]] bool any() const { return keepDays > 0 || maxBytes > 0; }
};

struct StoredFile {
    std::filesystem::path           path;
    std::uint64_t                   size = 0;
    std::filesystem::file_time_type time;
    bool                            kept = false; // see isKept
};

// "<name>.brec.zst": a recording packed by compressRecording, which checked it first.
[[nodiscard]] bool isCompressed(std::filesystem::path const& file);
// "<name>.brec.keep" lies beside the recording, packed or not.
[[nodiscard]] bool isKept(std::filesystem::path const& file);

// The .brec and .brec.zst files of the folder, oldest first.
[[nodiscard]] std::vector<StoredFile> listRecordings(std::filesystem::path const& dir);

// What the rules would remove, oldest first: files that are too old, then as many as it takes to get below maxBytes.
// Never a file that is kept, younger than a day, or without a valid END (still being written, or cut off and the only
// original there is).
[[nodiscard]] std::vector<StoredFile>
planCleanup(std::vector<StoredFile> const& files, StorageRules const& rules, std::filesystem::file_time_type now);

// Deletes a file of a plan. False, and the file stays: it changed since, was marked to be kept, or someone has it open.
bool removeRecording(StoredFile const& file);

} // namespace beous
