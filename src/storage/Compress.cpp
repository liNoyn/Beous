#include "storage/Compress.h"

#include <algorithm>
#include <fstream>
#include <memory>
#include <set>
#include <system_error>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>
#include <zstd.h>

#include "mod/Common.h"
#include "recording/Brec.h"
#include "storage/File.h"
#include "storage/Storage.h"

namespace beous {

namespace {

namespace fs = std::filesystem;
using State  = CompressResult::State;

constexpr int         kLevel = 3; // 9 saved 2% more of the file at a quarter of the speed (2026-12-18)
constexpr std::size_t kBlock = 1u << 20;

// Nothing: done. Otherwise what failed; stopping is told by `stop`.
char const* pack(File const& in, File const& out, std::uint64_t size, std::atomic<bool> const& stop) {
    std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> z(ZSTD_createCCtx(), &ZSTD_freeCCtx);
    if (!z || ZSTD_isError(ZSTD_CCtx_setParameter(z.get(), ZSTD_c_compressionLevel, kLevel))
        || ZSTD_isError(ZSTD_CCtx_setParameter(z.get(), ZSTD_c_checksumFlag, 1))
        || ZSTD_isError(ZSTD_CCtx_setPledgedSrcSize(z.get(), size)))
        return "Zstandard could not be set up";
    std::string from(kBlock, '\0'), to(ZSTD_CStreamOutSize(), '\0');
    for (bool last = false; !last;) {
        if (stop) return nullptr;
        std::size_t n = 0;
        if (!in.read(from.data(), from.size(), n)) return "reading the original failed";
        last = n < from.size();
        ZSTD_inBuffer src{from.data(), n, 0};
        for (std::size_t left = 1; last ? left != 0 : src.pos < src.size;) {
            ZSTD_outBuffer dst{to.data(), to.size(), 0};
            left = ZSTD_compressStream2(z.get(), &dst, &src, last ? ZSTD_e_end : ZSTD_e_continue);
            if (ZSTD_isError(left)) return "compressing failed";
            if (!out.write(std::string_view(to.data(), dst.pos))) return "writing the compressed file failed";
        }
    }
    return FlushFileBuffers(out.h) ? nullptr : "writing the compressed file failed";
}

// Whether the compressed file is exactly the original, one whole frame and nothing else.
bool same(File const& original, File const& packed, std::atomic<bool> const& stop) {
    std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> z(ZSTD_createDCtx(), &ZSTD_freeDCtx);
    LARGE_INTEGER                                        zero{};
    if (!z || !SetFilePointerEx(original.h, zero, nullptr, FILE_BEGIN) || !SetFilePointerEx(packed.h, zero, nullptr, FILE_BEGIN)) return false;
    std::string from(ZSTD_DStreamInSize(), '\0'), to(kBlock, '\0'), wanted(kBlock, '\0');
    std::size_t left = 1, got = 0;
    while (!stop) {
        std::size_t n = 0;
        if (!packed.read(from.data(), from.size(), n)) return false;
        if (!n) return left == 0 && original.read(wanted.data(), 1, got) && got == 0;
        ZSTD_inBuffer src{from.data(), n, 0};
        for (bool more = true; more;) {
            if (left == 0) return false; // data after the frame
            ZSTD_outBuffer dst{to.data(), to.size(), 0};
            left = ZSTD_decompressStream(z.get(), &dst, &src);
            if (ZSTD_isError(left) || !original.read(wanted.data(), dst.pos, got) || got != dst.pos
                || !std::equal(to.begin(), to.begin() + static_cast<std::ptrdiff_t>(dst.pos), wanted.begin()))
                return false;
            more = src.pos < src.size || dst.pos == dst.size; // a full buffer may leave more inside
            if (left == 0 && src.pos == src.size) more = false;
        }
    }
    return false;
}

// The recordings that requests of /beous convert are waiting for.
std::set<std::string> requested(fs::path const& dir) {
    std::set<std::string> names;
    std::error_code       ec;
    for (fs::directory_iterator it(dir / ".convert" / "requests", ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != L".json") continue;
        std::ifstream in(it->path(), std::ios::binary);
        auto          j = nlohmann::json::parse(in, nullptr, false);
        if (j.is_object() && j.contains("recording") && j["recording"].is_string()) names.insert(j["recording"].get<std::string>());
    }
    return names;
}

} // namespace

CompressResult compressRecording(fs::path const& file, std::uint64_t keepFree, std::atomic<bool> const& stop) {
    CompressResult  r;
    std::error_code ec;
    auto            fail = [&](char const* why) {
        r.state   = stop ? State::stopped : State::failed;
        r.problem = stop ? "" : why;
        return r;
    };
    StoredFile original{file, fs::file_size(file, ec), {}, false};
    if (ec) return r;
    original.time = fs::last_write_time(file, ec);
    if (ec || isKept(file)) return r;
    // Nobody is writing it, and nobody can write or delete it meanwhile; a converter can still read it.
    File in(file, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING);
    if (!in) return r;
    if (auto ends = endsWithBrecEnd(file); !ends || !*ends) return r;
    auto target = file, part = file;
    target += L".zst", part += L".zst.part";
    if (fs::exists(target, ec)) { // from a pass that could not delete the original
        File packed(target, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING);
        if (!packed) return r;
        if (!same(in, packed, stop)) return fail("there is another file with the name of the compressed one");
    } else {
        auto space = fs::space(file.parent_path(), ec);
        if (ec || space.available < keepFree || space.available - keepFree < ZSTD_compressBound(original.size)) return fail("not enough free disk space");
        char const* failed = nullptr;
        {
            File out(part, GENERIC_READ | GENERIC_WRITE, 0, CREATE_ALWAYS);
            if (!out) return r; // another server is at it
            failed = pack(in, out, original.size, stop);
            if (!failed && !same(in, out, stop)) failed = "the compressed file did not give back the original";
        }
        // As old as the original: keepDays and /beous convert go by that.
        if (!failed && !stop) {
            fs::last_write_time(part, original.time, ec);
            if (ec || !MoveFileExW(part.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) failed = "naming the compressed file failed";
        }
        if (failed || stop) {
            fs::remove(part, ec);
            return fail(failed ? failed : "");
        }
    }
    in.close();
    r.before = original.size, r.after = fs::file_size(target, ec);
    // In use: both stay, and the next pass only compares them.
    r.state = removeRecording(original) ? State::done : State::skipped;
    return r;
}

void Compressor::start(fs::path const& dir, std::uint64_t keepFree, Log log) {
    if (mRunning) return;
    stop();
    mStop    = false;
    mRunning = true;
    mThread  = std::thread([this, dir, keepFree, log = std::move(log)] {
        SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN); // after the server's own disk and CPU use
        try {
            pass(dir, keepFree, log);
        } catch (std::exception const& e) {
            log(true, std::string("Cannot compress recordings: ") + e.what());
        }
        mRunning = false;
    });
}

void Compressor::stop() {
    mStop = true;
    if (mThread.joinable()) mThread.join();
}

void Compressor::pass(fs::path const& dir, std::uint64_t keepFree, Log const& log) {
    std::vector<fs::path> files;
    std::error_code       ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code ignored;
        if (!it->is_regular_file(ignored)) continue;
        // One that was interrupted. One that another server is writing cannot be deleted.
        if (it->path().filename().wstring().ends_with(L".brec.zst.part")) fs::remove(it->path(), ignored);
        else if (it->path().extension() == L".brec") files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    for (auto& file : files) {
        auto now = std::chrono::steady_clock::now();
        if (auto it = mRetry.find(file); it != mRetry.end() && now < it->second) continue;
        mRetry.erase(file);
        auto name = utf8(file.filename());
        if (requested(dir).contains(name)) continue;
        auto r = compressRecording(file, keepFree, mStop);
        if (mStop) return;
        if (r.state == State::done)
            log(false, "Compressed " + name + ": " + std::to_string(r.before >> 20) + " MiB to " + std::to_string(r.after >> 20) + " MiB");
        else if (r.state == State::failed) {
            log(true, "Cannot compress " + name + ": " + r.problem + ". The original is unchanged; trying again in an hour");
            mRetry[file] = now + std::chrono::hours(1);
        } else if (r.before) mRetry[file] = now + std::chrono::minutes(10); // packed, but someone still reads the original
    }
}

} // namespace beous
