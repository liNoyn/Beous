#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <nlohmann/json.hpp>

#include "mod/Common.h"
#include "recording/Packets.h"

namespace beous {

// Config maxQueueMiB / maxFileMiB, 0: no limit (the default; how much memory and disk a recording may take is left
// to whoever installs Beous).
inline std::atomic<std::uint64_t> gMaxQueueBytes{0}; // bytes waiting for the writer thread
inline std::atomic<std::uint64_t> gMaxFileBytes{0};

// ------------------------------------------------------------------ one .brec file, written by its own thread

// How a recording ended. Anything but `failed` is a file that converts.
struct SaveResult {
    enum class Kind {
        complete, // everything recorded is in the file
        cut,      // a whole file that ends early: a limit, or the disk running low
        failed    // writing failed: the end of the file is missing or damaged
    };
    Kind          kind = Kind::complete;
    std::string   reason;        // cut: queue-full, size-limit, disk-low. failed: write-failed
    std::string   stage;         // failed: record, flush, end, close
    std::uint64_t unwritten = 0; // records known not to be in the file
    std::uint64_t flushed   = 0; // bytes known to have been handed to the system

    [[nodiscard]] bool complete() const { return kind == Kind::complete; }
    [[nodiscard]] bool failed() const { return kind == Kind::failed; }
    // What to tell people when the recording is not complete.
    [[nodiscard]] std::string text() const {
        auto n = std::to_string(unwritten);
        if (kind == Kind::cut) return "cut short (" + reason + ", " + n + " records not written)";
        if (kind == Kind::failed) // what was in the stream's buffer is lost too, and not counted
            return "NOT saved completely (" + reason + " at " + stage + (unwritten ? ", at least " + n + " records lost" : "")
                 + ", only the first " + std::to_string(flushed) + " bytes are certain)";
        return "saved";
    }
};

class Recording {
public:
    Recording(std::filesystem::path path, std::string const& header, std::string player, Clock::time_point origin)
    : mPath(std::move(path)),
      mPlayer(std::move(player)),
      mOrigin(origin) {
        mOut.open(mPath, std::ios::binary | std::ios::trunc);
        if (!mOut) throw std::runtime_error("cannot open " + mPath.string());
        std::string head = "BREC1\n";
        putBE32(head, static_cast<std::uint32_t>(header.size()));
        head += header;
        mOut.write(head.data(), static_cast<std::streamsize>(head.size()));
        mOut.flush(); // a live converter may open the file at once
        if (!mOut) {
            mOut.close();
            std::error_code ignored;
            std::filesystem::remove(mPath, ignored); // nothing is in it
            throw std::runtime_error("cannot write to " + mPath.string());
        }
        mWritten = mFlushed = head.size();
        mThread  = std::thread([this] { run(); });
    }
    ~Recording() { finish({}); }

    void packet(Clock::time_point at, std::string_view data) { push(1, at, data); }
    void event(Clock::time_point at, nlohmann::json const& e) { push(2, at, e.dump()); }

    // Writes END after everything queued and closes the file. With a reason (only "disk-low"), what is still queued
    // is dropped and END says why the file ended ("limit"); the file is still a complete prefix of the stream.
    // Returns how it went; called again, the same result.
    SaveResult finish(std::string const& reason) {
        {
            std::unique_lock lock(mMutex);
            if (mClosing) {
                mCv.wait(lock, [this] { return mClosed; });
                return result();
            }
            mClosing = true;
            if (mLimit.empty() && mStop.empty()) mLimit = reason;
        }
        mCv.notify_all();
        if (mThread.joinable()) mThread.join();
        std::lock_guard lock(mMutex);
        return result();
    }
    // Once, when the file ended by itself (a limit, a write error) while the recording was still going on.
    [[nodiscard]] std::optional<SaveResult> endedEarly() {
        std::lock_guard lock(mMutex);
        if (!mClosed || mClosing || mAnnounced) return std::nullopt;
        mAnnounced = true;
        return result();
    }

    [[nodiscard]] std::string const&           player() const { return mPlayer; }
    std::string                                connectionId; // the BREC connection marker this file started with
    // Ended by a limit (size, queue) or a write error: the session starts a new part.
    [[nodiscard]] bool stopped() {
        std::lock_guard lock(mMutex);
        return !mStop.empty() || !mLimit.empty() || mEnded;
    }
    [[nodiscard]] std::filesystem::path const& path() const { return mPath; }
    [[nodiscard]] std::uint64_t                written() const { return mWritten.load(); }
    // The size at which this file stops (0: config maxFileMiB; both 0: never). A large camera's parts get more
    // (Group::limitBytes).
    std::atomic<std::uint64_t>                 maxBytes{0};
    [[nodiscard]] std::uint64_t                limit() const {
        auto own = maxBytes.load();
        return own ? own : gMaxFileBytes.load();
    }
    [[nodiscard]] std::uint64_t                elapsedMs() const {
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - mOrigin).count()
        );
    }

private:
    [[nodiscard]] SaveResult result() const { // mMutex held
        SaveResult r;
        if (!mStop.empty()) r.kind = SaveResult::Kind::failed, r.reason = mStop, r.stage = mStage;
        else if (!mLimit.empty()) r.kind = SaveResult::Kind::cut, r.reason = mLimit;
        r.unwritten = mUnwritten;
        r.flushed   = mFlushed;
        return r;
    }
    // After a write, a flush or the close (mMutex held). An error stays in the stream, so the first one is kept.
    void check(bool ok, char const* stage) {
        if (ok || !mStop.empty()) return;
        mStop  = "write-failed";
        mStage = stage;
    }

    void push(std::uint8_t type, Clock::time_point at, std::string_view data) {
        std::lock_guard lock(mMutex);
        if (mClosing) return;
        auto maxQueue = gMaxQueueBytes.load();
        if (!mStop.empty() || !mLimit.empty() || (maxQueue && mQueued + data.size() + 9 > maxQueue)) {
            // The file ends here: nothing after this packet is written, so it stays a complete prefix of the stream.
            if (mStop.empty() && mLimit.empty()) mLimit = "queue-full";
            ++mUnwritten;
            mCv.notify_all();
            return;
        }
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(at - mOrigin).count();
        // No record time may go backwards ("gapOrder": "sequence-v1"); packets and input come from different threads.
        auto t = std::max(static_cast<std::uint32_t>(std::clamp<long long>(ms, 0, 0xffffffffLL)), mLastMs);
        mLastMs = t;
        std::string rec;
        rec.reserve(data.size() + 9);
        rec.push_back(static_cast<char>(type));
        putBE32(rec, t);
        putBE32(rec, static_cast<std::uint32_t>(data.size()));
        rec.append(data);
        mQueued += rec.size();
        mQueue.push_back(std::move(rec));
        mCv.notify_all();
    }

    void run() {
        std::unique_lock lock(mMutex);
        // Flushed at least once a second ("live": "tail-v1"): a live converter follows the file as it grows.
        auto lastFlush = Clock::now();
        bool dirty     = false;
        auto flush     = [&] {
            lock.unlock();
            mOut.flush();
            bool ok = static_cast<bool>(mOut);
            lock.lock();
            check(ok, "flush");
            if (ok) mFlushed = mWritten.load();
            dirty     = false;
            lastFlush = Clock::now();
        };
        for (;;) {
            mCv.wait_for(lock, std::chrono::seconds(1), [this] {
                return !mQueue.empty() || mClosing || !mStop.empty() || !mLimit.empty();
            });
            // Ended by a limit (or finish() with a reason) or a write error: END now, drop the rest. Dropping the
            // tail keeps the file a complete prefix, so it is not counted as lost ("dropped" means records announced
            // missing by GAP records, which Beous never writes).
            if ((!mStop.empty() || !mLimit.empty()) && !mEnded) break;
            if (mQueue.empty()) {
                if (mClosing) break;
                if (dirty) flush(); // idle: hand over what was written
                continue;
            }
            if (dirty && Clock::now() - lastFlush >= std::chrono::seconds(1)) {
                flush(); // busy: once a second
                if (!mStop.empty()) break;
            }
            dirty = true;
            auto rec = std::move(mQueue.front());
            mQueue.pop_front();
            mQueued -= rec.size();
            lock.unlock();
            mOut.write(rec.data(), static_cast<std::streamsize>(rec.size()));
            bool failed = !mOut;
            if (!failed) mWritten += rec.size();
            lock.lock();
            ++mOffered; // only PACKET and EVENT are queued
            // A failed write may leave half a record: the file is broken ("stop"). A limit only ends it ("limit"):
            // converters reject an END with "stop", and a file cut at a record boundary converts.
            check(!failed, "record");
            if (failed) ++mUnwritten;
            else if (mLimit.empty() && limit() && mWritten.load() > limit()) mLimit = "size-limit";
        }
        mUnwritten += mQueue.size();
        mQueue.clear();
        mQueued = 0;
        nlohmann::json end{{"offered", mOffered}, {"dropped", 0}};
        if (!mStop.empty()) end["stop"] = mStop;
        else if (!mLimit.empty()) end["limit"] = mLimit;
        auto        body = end.dump();
        std::string rec;
        rec.push_back(4);
        putBE32(rec, mLastMs);
        putBE32(rec, static_cast<std::uint32_t>(body.size()));
        rec += body;
        mEnded = true;
        lock.unlock();
        mOut.write(rec.data(), static_cast<std::streamsize>(rec.size()));
        bool wrote = static_cast<bool>(mOut);
        mOut.flush();
        bool flushed = static_cast<bool>(mOut);
        mOut.close();
        bool closed = static_cast<bool>(mOut);
        lock.lock();
        check(wrote, "end");
        check(flushed, "flush");
        check(closed, "close");
        if (flushed) mFlushed = mWritten += rec.size();
        mClosed = true;
        mCv.notify_all();
        // A stop by a limit leaves the thread here; finish() still joins it.
        mCv.wait(lock, [this] { return mClosing; });
    }

    std::filesystem::path      mPath;
    std::string                mPlayer;
    Clock::time_point          mOrigin;
    std::ofstream              mOut;
    std::thread                mThread;
    std::mutex                 mMutex;
    std::condition_variable    mCv;
    std::deque<std::string>    mQueue;
    std::size_t                mQueued       = 0;
    std::uint64_t              mOffered      = 0;
    std::uint32_t              mLastMs       = 0;
    std::atomic<std::uint64_t> mWritten{0};
    std::uint64_t              mFlushed   = 0;
    std::uint64_t              mUnwritten = 0;
    std::string                mStop;  // the file is broken (write error)
    std::string                mStage; // what was being written then
    std::string                mLimit; // the file ended early but whole (queue-full, size-limit, disk-low)
    bool                       mClosing = false;
    bool                       mEnded     = false;
    bool                       mClosed    = false; // the file is closed, the result is known
    bool                       mAnnounced = false; // endedEarly() told it
};

} // namespace beous
