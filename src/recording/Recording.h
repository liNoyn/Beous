#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#include <nlohmann/json.hpp>

#include "mod/Common.h"
#include "recording/Brec.h"
#include "recording/Packets.h"
#include "recording/Policy.h"
#include "recording/QueueBudget.h"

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
    std::string   reason;        // cut: queue-full, memory-limit, size-limit, time-limit, record-too-large, disk-low. failed: write-failed
    std::string   stage;         // failed: record, flush, end, close
    std::uint64_t unwritten = 0; // records known not to be in the file
    std::uint64_t flushed   = 0; // bytes known to have been handed to the system

    [[nodiscard]] bool complete() const { return kind == Kind::complete; }
    [[nodiscard]] bool failed() const { return kind == Kind::failed; }
    // The disk did not do its part: starting again at once would end the same way.
    [[nodiscard]] bool diskTrouble() const { return failed() || reason == "queue-full" || reason == "memory-limit"; }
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

// Where a recording's bytes go. Each call returns whether it, and everything before it, worked. Tests put one here
// that fails or is slow.
class RecordingOutput {
public:
    virtual ~RecordingOutput()               = default;
    virtual bool write(std::string_view data) = 0;
    virtual bool flush()                      = 0; // hand everything to the system
    virtual bool close()                      = 0;
};

class FileOutput : public RecordingOutput {
public:
    explicit FileOutput(std::filesystem::path const& path) : mOut(path, std::ios::binary | std::ios::trunc) {
        if (!mOut) throw std::runtime_error("cannot open " + utf8(path));
    }
    bool write(std::string_view d) override {
        mOut.write(d.data(), static_cast<std::streamsize>(d.size()));
        return static_cast<bool>(mOut);
    }
    bool flush() override { return static_cast<bool>(mOut.flush()); }
    bool close() override {
        mOut.close();
        return static_cast<bool>(mOut);
    }

private:
    std::ofstream mOut;
};

class Recording {
public:
    Recording(
        std::filesystem::path            path,
        std::string const&               header,
        std::string                      player,
        Clock::time_point                origin,
        std::unique_ptr<RecordingOutput> out = nullptr
    )
    : mPath(std::move(path)),
      mPlayer(std::move(player)),
      mOrigin(origin),
      mOut(out ? std::move(out) : std::make_unique<FileOutput>(mPath)) {
        std::string head = "BREC1\n";
        putBE32(head, static_cast<std::uint32_t>(header.size()));
        head += header;
        try {
            // Flushed: a live converter may open the file at once.
            if (!mOut->write(head) || !mOut->flush()) throw std::runtime_error("cannot write to " + utf8(mPath));
            mWritten = mFlushed = head.size();
            mThread             = std::thread([this] { run(); });
        } catch (...) {
            mOut->close();
            std::error_code ignored;
            std::filesystem::remove(mPath, ignored); // nothing is in it
            throw;
        }
    }
    ~Recording() {
        close({});
        if (mThread.joinable()) mThread.join();
    }
    Recording(Recording const&)            = delete;
    Recording& operator=(Recording const&) = delete;

    void packet(Clock::time_point at, std::string_view data) { push(1, at, data); }
    void event(Clock::time_point at, nlohmann::json const& e) {
        // Text that is not UTF-8 is replaced instead of throwing.
        push(2, at, e.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
    }

    // Writes END after everything queued and closes the file. With a reason (only "disk-low"), what is still queued
    // is dropped and END says why the file ended ("limit"); the file is still a complete prefix of the stream.
    // Returns how it went once the file is closed; called again, the same result.
    SaveResult finish(std::string const& reason) {
        close(reason);
        std::unique_lock lock(mMutex);
        mCv.wait(lock, [this] { return mClosed; });
        return result();
    }
    // The same, but waits no longer than `until`: nothing when the file is still being written then. The writer
    // thread goes on; ask again later.
    [[nodiscard]] std::optional<SaveResult> finish(std::string const& reason, Clock::time_point until) {
        close(reason);
        std::unique_lock lock(mMutex);
        if (!mCv.wait_until(lock, until, [this] { return mClosed; })) return std::nullopt;
        return result();
    }
    // How it went so far: the reason is known before the file is closed.
    [[nodiscard]] SaveResult state() {
        std::lock_guard lock(mMutex);
        return result();
    }
    // Bytes waiting to be written, the record being written included.
    [[nodiscard]] std::size_t queued() {
        std::lock_guard lock(mMutex);
        return mQueued;
    }
    // How long the record that is next has waited, and the longest any had to.
    struct Delay {
        std::chrono::milliseconds now{0}, most{0};
    };
    [[nodiscard]] Delay delay() {
        std::lock_guard lock(mMutex);
        Delay           d{{}, std::chrono::duration_cast<std::chrono::milliseconds>(mMostDelay)};
        if (!mQueue.empty())
            d.now = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - mQueue.front().since);
        d.most = std::max(d.most, d.now);
        return d;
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
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - mOrigin).count();
        return static_cast<std::uint64_t>(std::max<long long>(ms, 0));
    }

private:
    struct Item {
        std::string       bytes;
        Clock::time_point since;
    };

    void close(std::string const& reason) {
        {
            std::lock_guard lock(mMutex);
            if (mClosing) return;
            mClosing = true;
            if (mLimit.empty() && mStop.empty()) mLimit = reason;
        }
        mCv.notify_all();
    }
    // Takes room for a record of `size` bytes, or says why the file ends here (mMutex held).
    [[nodiscard]] char const* reserve(std::size_t size, long long ms) {
        if (size > kMaxBrecRecord) return "record-too-large"; // no reader would take it
        if (ms >= std::chrono::duration_cast<std::chrono::milliseconds>(kMaxFile).count()) return "time-limit";
        if (auto max = gMaxQueueBytes.load(); max && (mQueued > max || size > max - mQueued)) return "queue-full";
        if (!gQueueBudget.reserve(mQueued, size)) return "memory-limit";
        mQueued += size;
        return nullptr;
    }
    void release(std::size_t bytes) { // mMutex held
        mQueued -= bytes;
        gQueueBudget.release(bytes);
    }
    [[nodiscard]] SaveResult result() const { // mMutex held
        SaveResult r;
        if (!mStop.empty()) r.kind = SaveResult::Kind::failed, r.reason = mStop, r.stage = mStage;
        else if (!mLimit.empty()) r.kind = SaveResult::Kind::cut, r.reason = mLimit;
        r.unwritten = mUnwritten;
        r.flushed   = mFlushed;
        return r;
    }
    // After a write, a flush or the close (mMutex held). The first failure is the one that counts.
    void check(bool ok, char const* stage) {
        if (ok || !mStop.empty()) return;
        mStop  = "write-failed";
        mStage = stage;
    }

    void push(std::uint8_t type, Clock::time_point at, std::string_view data) {
        std::lock_guard lock(mMutex);
        if (mClosing) return;
        auto ms    = std::chrono::duration_cast<std::chrono::milliseconds>(at - mOrigin).count();
        auto size  = data.size() + 9;
        bool ended = !mStop.empty() || !mLimit.empty();
        auto why   = ended ? nullptr : reserve(size, ms);
        if (ended || why) {
            // The file ends here: nothing after this packet is written, so it stays a complete prefix of the stream.
            if (why) mLimit = why;
            ++mUnwritten;
            mCv.notify_all();
            return;
        }
        // No record time may go backwards ("gapOrder": "sequence-v1"); packets and input come from different threads.
        auto t = std::max(static_cast<std::uint32_t>(std::clamp<long long>(ms, 0, 0xffffffffLL)), mLastMs);
        try {
            std::string rec;
            rec.reserve(size);
            rec.push_back(static_cast<char>(type));
            putBE32(rec, t);
            putBE32(rec, static_cast<std::uint32_t>(data.size()));
            rec.append(data);
            mQueue.push_back({std::move(rec), Clock::now()});
        } catch (std::bad_alloc const&) { // the server is out of memory: this file ends, whole, without it
            release(size);
            mLimit = "memory-limit";
            ++mUnwritten;
            mCv.notify_all();
            return;
        }
        mLastMs = t;
        mCv.notify_all();
    }

    void run() {
        std::unique_lock lock(mMutex);
        // Flushed at least once a second ("live": "tail-v1"): a live converter follows the file as it grows.
        auto          lastFlush = Clock::now();
        bool          dirty     = false;
        std::uint32_t lastMs    = 0; // of the last record in the file
        auto          flush     = [&] {
            lock.unlock();
            bool ok = mOut->flush();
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
            if (!mStop.empty() || !mLimit.empty()) break;
            if (mQueue.empty()) {
                if (mClosing) break;
                if (dirty) flush(); // idle: hand over what was written
                continue;
            }
            if (dirty && Clock::now() - lastFlush >= std::chrono::seconds(1)) {
                flush(); // busy: once a second
                if (!mStop.empty()) break;
            }
            dirty     = true;
            auto item = std::move(mQueue.front());
            mQueue.pop_front();
            auto size  = item.bytes.size();
            mMostDelay = std::max(mMostDelay, Clock::now() - item.since);
            lock.unlock();
            bool ok = mOut->write(item.bytes);
            if (ok) mWritten += size, lastMs = timeOf(item.bytes);
            std::string().swap(item.bytes); // before its room is given to others
            lock.lock();
            release(size);
            // A failed write may leave half a record: the file is broken. A limit only ends it: a file cut at a
            // record boundary converts.
            check(ok, "record");
            if (!ok) ++mUnwritten;
            else {
                ++mOffered; // only PACKET and EVENT are queued
                if (mLimit.empty() && limit() && mWritten.load() > limit()) mLimit = "size-limit";
            }
        }
        {
            // Freed without the lock: a long queue takes a while, and the server's thread may be at the door.
            auto rest = std::exchange(mQueue, {});
            mUnwritten += rest.size();
            mEnded      = true; // nothing is queued from here on (stopped, or closing)
            lock.unlock();
            rest = {};
            lock.lock();
            release(mQueued);
        }
        bool broken = !mStop.empty();
        auto end    = makeBrecEnd(lastMs, {mOffered, 0, mLimit, {}});
        lock.unlock();
        // After a failure nothing more is written: an END behind half a record would only look like one. A file
        // without END is what Recovery looks for.
        bool wrote   = broken || mOut->write(end);
        bool flushed = !broken && wrote && mOut->flush();
        bool closed  = mOut->close();
        lock.lock();
        check(wrote, "end");
        check(flushed, "flush");
        check(closed, "close");
        if (flushed) mFlushed = mWritten += end.size();
        mClosed = true;
        mCv.notify_all();
        // A stop by a limit leaves the thread here; the destructor joins it.
        mCv.wait(lock, [this] { return mClosing; });
    }
    static std::uint32_t timeOf(std::string const& rec) {
        std::uint32_t ms = 0;
        for (int i = 1; i <= 4; ++i) ms = ms << 8 | static_cast<std::uint8_t>(rec[static_cast<std::size_t>(i)]);
        return ms;
    }

    std::filesystem::path            mPath;
    std::string                      mPlayer;
    Clock::time_point                mOrigin;
    std::unique_ptr<RecordingOutput> mOut; // the writer thread's, once it runs
    std::thread                      mThread;
    std::mutex                       mMutex;
    std::condition_variable          mCv;
    std::deque<Item>                 mQueue;
    std::size_t                      mQueued = 0;
    Clock::duration                  mMostDelay{};
    std::uint64_t                    mOffered = 0;
    std::uint32_t                    mLastMs  = 0;
    std::atomic<std::uint64_t>       mWritten{0};
    std::uint64_t                    mFlushed   = 0;
    std::uint64_t                    mUnwritten = 0;
    std::string                      mStop;  // the file is broken (write error)
    std::string                      mStage; // what was being written then
    std::string                      mLimit; // the file ended early but whole (queue-full, size-limit, disk-low)
    bool                             mClosing = false;
    bool                             mEnded     = false;
    bool                             mClosed    = false; // the file is closed, the result is known
    bool                             mAnnounced = false; // endedEarly() told it
};

} // namespace beous
