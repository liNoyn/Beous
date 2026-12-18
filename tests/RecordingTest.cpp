#include <windows.h>

#include <deque>
#include <random>
#include <tuple>

#include "Outputs.h"
#include "Test.h"

using namespace beous;
using namespace std::chrono_literals;
using Kind = SaveResult::Kind;

static Clock::time_point now() { return Clock::now(); }

static BrecScan scan(std::string const& data) {
    test::Folder dir;
    test::write(dir / "x.brec", data);
    std::atomic<bool> go{false};
    return scanBrec(dir / "x.brec", go);
}

template <class F>
static bool soon(F const& f) { // within 10 s
    for (int i = 0; i < 2000; ++i, std::this_thread::sleep_for(5ms))
        if (f()) return true;
    return false;
}

TEST(recording_complete) {
    test::Folder dir;
    Recording    r(dir / "a.brec", R"({"format":1})", "T", now());
    for (int i = 0; i < 100; ++i) r.packet(now(), std::string(1000, 'x'));
    r.event(now(), {{"e", "title"}});
    auto a = r.finish({}), b = r.finish("disk-low");
    CHECK(a.complete() && b.complete() && a.unwritten == 0);
    CHECK(a.flushed == std::filesystem::file_size(dir / "a.brec") && b.flushed == a.flushed);
    auto s = scan(test::read(dir / "a.brec"));
    CHECK(s.state == BrecScan::State::complete && s.records == 101);
    CHECK(test::read(dir / "a.brec").ends_with(R"({"dropped":0,"offered":101})"));
    CHECK(!r.endedEarly());
    CHECK(gQueueBudget.used() == 0);
}

TEST(recording_header_fails) {
    for (bool flush : {false, true}) {
        auto disk                                   = std::make_shared<Disk>();
        (flush ? disk->failFlush : disk->failWrite) = 0;
        bool threw                                  = false;
        try {
            record(disk);
        } catch (std::runtime_error const&) {
            threw = true;
        }
        CHECK(threw);
    }
    test::Folder dir;
    bool         threw = false;
    try {
        Recording r(dir / "missing/a.brec", "{}", "T", now());
    } catch (std::runtime_error const&) {
        threw = true;
    }
    CHECK(threw);
}

// Every stage that can fail, one at a time: never reported as saved, and the numbers are right.
TEST(recording_each_stage_fails) {
    struct {
        char const* stage;
        int         write, flush;
        bool        close;
        unsigned    unwritten;
    } const cases[] = {{"record", 3, -1, false, 8}, {"end", 11, -1, false, 0}, {"flush", -1, 1, false, 0}, {"close", -1, -1, true, 0}};
    for (auto& c : cases) {
        auto disk       = std::make_shared<Disk>();
        disk->failWrite = c.write;
        disk->failFlush = c.flush;
        disk->failClose = c.close;
        auto r          = record(disk);
        auto header     = disk->data.size();
        disk->blocked   = true;
        for (int i = 0; i < 10; ++i) r->packet(now(), "0123456789");
        disk->blocked = false;
        auto a        = r->finish({});
        CHECK(a.failed() && a.diskTrouble() && a.stage == c.stage);
        CHECK(a.unwritten == c.unwritten);
        CHECK(a.text().starts_with("NOT saved completely"));
        CHECK(a.flushed == (c.close ? disk->data.size() : header));
        // Nothing follows half a record, and what is whole before it can be recovered.
        auto s = scan(disk->data);
        CHECK(s.records == 10 - c.unwritten && (s.recoverable() || s.finished()));
        CHECK(gQueueBudget.used() == 0);
    }
}

TEST(recording_flush_fails_while_running) {
    auto disk       = std::make_shared<Disk>();
    disk->failFlush = 1;
    auto r          = record(disk);
    r->packet(now(), "x");
    CHECK(soon([&] { return r->stopped(); }));
    std::optional<SaveResult> early;
    CHECK(soon([&] { return (early = r->endedEarly()).has_value(); }));
    CHECK(early && early->stage == "flush");
    CHECK(!r->endedEarly()); // told once
}

// A real file that Windows refuses to write.
TEST(recording_file_refused) {
    test::Folder dir;
    auto         r = std::make_shared<Recording>(dir / "a.brec", "{}", "T", now());
    auto h = CreateFileW((dir / "a.brec").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE && LockFile(h, 1u << 20, 0, 0xffffffff, 0));
    for (int i = 0; i < 100; ++i) r->packet(now(), std::string(65536, 'x'));
    CHECK(soon([&] { return r->stopped(); }));
    auto a = r->finish({});
    CloseHandle(h);
    CHECK(a.failed() && a.unwritten >= 84 && a.flushed <= (1u << 20));
}

TEST(recording_limits) {
    { // per file
        gMaxQueueBytes = 1u << 20;
        auto r         = record(std::make_shared<Disk>());
        r->packet(now(), std::string(3u << 20, 'x'));
        r->packet(now(), "x");
        auto a         = r->finish({});
        gMaxQueueBytes = 0;
        CHECK(a.kind == Kind::cut && a.reason == "queue-full" && a.unwritten == 2);
    }
    { // size
        auto disk   = std::make_shared<Disk>();
        auto r      = record(disk);
        r->maxBytes = 5000;
        for (int i = 0; i < 50; ++i) r->packet(now(), std::string(1000, 'x'));
        CHECK(soon([&] { return r->stopped(); }));
        auto a = r->finish({});
        auto s = scan(disk->data);
        CHECK(a.reason == "size-limit" && s.state == BrecScan::State::limited && s.records + a.unwritten == 50);
    }
    { // disk-low drops what waits
        auto disk     = std::make_shared<Disk>();
        auto r        = record(disk);
        disk->blocked = true;
        for (int i = 0; i < 50; ++i) r->packet(now(), "x");
        CHECK(!r->finish("disk-low", now()));
        disk->blocked = false;
        auto a        = r->finish({});
        auto s        = scan(disk->data);
        CHECK(a.reason == "disk-low" && !a.diskTrouble());
        CHECK(s.state == BrecScan::State::limited && s.records + a.unwritten == 50 && a.unwritten >= 49);
    }
    { // no reader takes a longer record
        auto r = record(std::make_shared<Disk>());
        r->packet(now(), std::string(kMaxBrecRecord, 'x'));
        CHECK(r->finish({}).reason == "record-too-large");
    }
    CHECK(gQueueBudget.used() == 0);
}

TEST(recording_text_that_is_not_utf8) {
    auto disk = std::make_shared<Disk>();
    auto r    = record(disk);
    r->event(now(), {{"title", "a\xff"}});
    CHECK(r->finish({}).complete());
    CHECK(scan(disk->data).records == 1);
}

// 45 and 46 days and the 32-bit limit, by an origin in the past.
TEST(recording_times) {
    auto run = [](Clock::duration age) {
        auto disk = std::make_shared<Disk>();
        auto r    = record(disk, now() - age);
        r->packet(now(), "x");
        auto a = r->finish({});
        auto s = scan(disk->data);
        CHECK(s.finished() || s.records == 0);
        return std::tuple(a, s);
    };
    auto [before, s1] = run(kMaxFile - 5s);
    CHECK(before.complete() && s1.records == 1 && s1.lastMs > 0xffffffffu / 100 * 92);
    auto [after, s2] = run(kMaxFile);
    CHECK(after.reason == "time-limit" && s2.records == 0);
    CHECK(std::get<0>(run(std::chrono::milliseconds(0xffffffffLL))).reason == "time-limit");
    CHECK(std::get<0>(run(std::chrono::hours(24 * 365))).reason == "time-limit");

    // Times that stand still, go back, or lie before the start.
    auto disk = std::make_shared<Disk>();
    auto t    = now();
    auto r    = record(disk, t);
    for (auto at : {t - 1h, t + 5s, t + 5s, t + 2s, t - 1s}) r->packet(at, "x");
    CHECK(r->finish({}).complete());
    auto s = scan(disk->data);
    CHECK(s.state == BrecScan::State::complete && s.records == 5 && s.lastMs == 5000);
    CHECK(record(std::make_shared<Disk>(), now() + 1h)->elapsedMs() == 0);
}

TEST(budget_edges) {
    QueueBudget b;
    CHECK(b.reserve(0, ~0ull)); // no limit, but never past 64 bits
    CHECK(!b.reserve(0, 1));
    b.release(~0ull);
    b.limit = 800;
    CHECK(!b.reserve(0, 801));
    CHECK(!b.reserve(0, 800)); // alone: 7/8
    CHECK(b.reserve(0, 700));
    CHECK(!b.reserve(700, 50) && b.reserve(0, 50));
    b.limit = 100; // lowered below what is used
    CHECK(!b.reserve(0, 1));
    b.release(750);
    CHECK(b.used() == 0 && b.peak() == ~0ull);
}

TEST(budget_many_threads) {
    QueueBudget              b;
    constexpr std::uint64_t  kLimit = 1u << 20;
    std::atomic<bool>        over{false};
    std::atomic<int>         refused{0};
    std::vector<std::thread> threads;
    b.limit = kLimit;
    for (int t = 0; t < 16; ++t)
        threads.emplace_back([&, t] {
            std::mt19937              rng(static_cast<unsigned>(t));
            std::deque<std::uint64_t> held;
            std::uint64_t             own = 0;
            for (int i = 0; i < 100000; ++i) {
                std::uint64_t size = rng() % 30000 + 1;
                if (b.reserve(own, size)) held.push_back(size), own += size;
                else ++refused;
                if (b.used() > kLimit) over = true;
                if (!held.empty() && rng() % 2) b.release(held.front()), own -= held.front(), held.pop_front();
            }
            b.release(own);
        });
    for (auto& t : threads) t.join();
    CHECK(!over && refused > 0 && b.used() == 0 && b.peak() <= kLimit);
}

// One file whose disk does not answer ends; fifteen others, written from as many threads, do not notice.
TEST(budget_slow_file_ends_alone) {
    gQueueBudget.limit = 8u << 20;
    auto stuck         = std::make_shared<Disk>();
    auto slow          = record(stuck);
    stuck->blocked     = true;
    std::vector<std::shared_ptr<Recording>> others;
    for (int i = 0; i < 15; ++i) others.push_back(record(std::make_shared<Disk>()));
    std::atomic<bool>        over{false};
    std::vector<std::thread> threads;
    threads.emplace_back([&] {
        for (int i = 0; i < 3000; ++i) slow->packet(now(), std::string(8192, 'x'));
    });
    for (auto& r : others)
        threads.emplace_back([&, r] {
            for (int i = 0; i < 300; ++i) {
                r->packet(now(), std::string(2000, 'x'));
                if (gQueueBudget.used() > gQueueBudget.limit) over = true;
                if (i % 10 == 0) std::this_thread::sleep_for(1ms);
            }
        });
    for (auto& t : threads) t.join();
    CHECK(!over && slow->stopped() && slow->state().reason == "memory-limit" && slow->state().diskTrouble());
    CHECK(slow->delay().now >= 1ms);
    for (auto& r : others) CHECK(r->finish({}).complete());
    stuck->blocked = false;
    auto a         = slow->finish({});
    auto s         = scan(stuck->data);
    CHECK(s.state == BrecScan::State::limited && s.records + a.unwritten == 3000);
    CHECK(gQueueBudget.used() == 0);
    gQueueBudget.limit = 0;
}

// Sixteen files that cannot be finished share one deadline.
TEST(finish_waits_once_for_all) {
    std::vector<std::shared_ptr<Disk>>      disks;
    std::vector<std::shared_ptr<Recording>> recs;
    for (int i = 0; i < 16; ++i) {
        disks.push_back(std::make_shared<Disk>());
        recs.push_back(record(disks.back()));
        disks.back()->blocked = true;
        recs.back()->packet(now(), "x");
    }
    auto start = now();
    for (auto& r : recs) CHECK(!r->finish({}, start + 15ms));
    CHECK(now() - start < 200ms); // 15 ms, and what a busy machine adds
    for (auto& r : recs) r->packet(now(), "late"); // ignored
    for (auto& d : disks) d->blocked = false;
    for (auto& r : recs) CHECK(r->finish({}).complete());
    for (auto& d : disks) CHECK(scan(d->data).records == 1);
}

TEST(finish_from_many_threads) {
    for (int round = 0; round < 50; ++round) {
        auto                     disk = std::make_shared<Disk>();
        auto                     r    = record(disk);
        std::vector<std::thread> threads;
        std::atomic<int>         whole{0};
        for (int t = 0; t < 4; ++t)
            threads.emplace_back([&] {
                for (int i = 0; i < 100; ++i) r->packet(now(), "x");
                whole += r->finish({}).complete();
            });
        for (auto& t : threads) t.join();
        CHECK(whole == 4 && scan(disk->data).state == BrecScan::State::complete);
    }
}

TEST(recording_1000_times) {
    test::Folder dir;
    DWORD        before = 0, after = 0;
    auto         once = [&] {
        Recording r(dir / "a.brec", "{}", "T", now());
        r.packet(now(), "x");
        CHECK(r.finish({}).complete());
    };
    for (int i = 0; i < 20; ++i) once();
    GetProcessHandleCount(GetCurrentProcess(), &before);
    for (int i = 0; i < 1000; ++i) once();
    GetProcessHandleCount(GetCurrentProcess(), &after);
    CHECK(after <= before + 5);
    CHECK(gQueueBudget.used() == 0);
}
