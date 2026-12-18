#include <windows.h>

#include <set>

#include "Outputs.h"
#include "Test.h"
#include "recording/Recovery.h"

using namespace beous;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using State  = BrecScan::State;

static std::string rec(int type, std::uint32_t ms, std::string const& body) {
    std::string r(1, static_cast<char>(type));
    putBE32(r, ms);
    putBE32(r, static_cast<std::uint32_t>(body.size()));
    return r + body;
}
static std::string const kHead  = std::string("BREC1\n\0\0\0\x0c", 10) + R"({"format":1})";
static std::string const kBody  = rec(2, 0, R"({"e":"server"})") + rec(1, 5, "abc") + rec(1, 5, "d") + rec(1, 70, "efgh");
static std::string const kWhole = kHead + kBody + rec(4, 70, R"({"dropped":0,"offered":4})");

static BrecScan scan(fs::path const& p) {
    std::atomic<bool> go{false};
    return scanBrec(p, go);
}

static std::vector<std::string> recover(fs::path const& dir, std::uint64_t keepFree = 0) {
    std::vector<std::string> log;
    Recovery                 r;
    r.start(dir, keepFree, [&](bool problem, std::string const& m) { log.push_back((problem ? "! " : "") + m); });
    while (r.running()) std::this_thread::sleep_for(1ms);
    r.stop();
    return log;
}

TEST(scan_whole_file) {
    test::Folder dir;
    test::write(dir / "a.brec", kWhole);
    auto s = scan(dir / "a.brec");
    CHECK(s.state == State::complete && s.records == 4 && s.lastMs == 70 && s.good == (kHead + kBody).size() && s.problem.empty());
    CHECK(endsWithBrecEnd(dir / "a.brec") == true);
    CHECK(scan(dir / "missing.brec").state == State::unreadable && !endsWithBrecEnd(dir / "missing.brec"));
}

TEST(scan_cut_at_every_byte) {
    test::Folder            dir;
    std::set<std::uint64_t> seen;
    for (std::size_t n = 0; n < kWhole.size(); ++n) {
        test::write(dir / "a.brec", kWhole.substr(0, n));
        auto s = scan(dir / "a.brec");
        CHECK(s.state == (n < kHead.size() ? State::notBrec : State::cut));
        CHECK(s.good <= n && endsWithBrecEnd(dir / "a.brec") == false);
        seen.insert(s.records);
    }
    CHECK(seen.size() == 5);
}

TEST(scan_damage) {
    struct {
        char const* what;
        std::string tail; // after the four records
        State       state;
        bool        ends; // what the end of the file alone says
    } const cases[] = {
        {"limit", rec(4, 70, R"({"dropped":0,"limit":"size-limit","offered":4})"), State::limited, true},
        {"stop", rec(4, 70, R"({"dropped":0,"offered":4,"stop":"write-failed"})"), State::writeFailed, false},
        {"another count", rec(4, 70, R"({"dropped":0,"offered":5})"), State::damaged, true},
        {"dropped without GAP", rec(4, 70, R"({"dropped":1,"offered":5})"), State::damaged, true},
        {"no offered", rec(4, 70, R"({"dropped":0})"), State::damaged, false},
        {"negative", rec(4, 70, R"({"dropped":0,"offered":-4})"), State::damaged, false},
        {"a fraction", rec(4, 70, R"({"dropped":0,"offered":4.5})"), State::damaged, false},
        {"text for a number", rec(4, 70, R"({"dropped":"0","offered":4})"), State::damaged, false},
        {"a number for text", rec(4, 70, R"({"dropped":0,"limit":1,"offered":4})"), State::damaged, false},
        {"not an object", rec(4, 70, "[4,0]"), State::damaged, false},
        {"not JSON", rec(4, 70, "offered"), State::damaged, false},
        {"more dropped than offered", rec(4, 70, R"({"dropped":9,"offered":4})"), State::damaged, false},
        {"data after END", rec(4, 70, R"({"dropped":0,"offered":4})") + "x", State::damaged, false},
        {"a time that goes back", rec(1, 69, "x"), State::damaged, false},
        {"END before the last record", rec(4, 69, R"({"dropped":0,"offered":4})"), State::damaged, true},
        {"unknown type", rec(5, 70, "x"), State::damaged, false},
        {"zeros", std::string(40, '\0'), State::damaged, false},
        {"too long", std::string("\1\0\0\0\x46\x7f\xff\xff\xff", 9) + "x", State::damaged, false},
        {"longer than the file", std::string("\1\0\0\0\x46\0\0\1\0", 9) + "x", State::cut, false},
        {"an empty packet", rec(1, 70, ""), State::damaged, false},
        {"an event that is not JSON", rec(2, 70, "{"), State::damaged, false},
        {"GAP without lost", rec(3, 70, "{}"), State::damaged, false},
    };
    test::Folder dir;
    for (auto& c : cases) {
        test::write(dir / "a.brec", kHead + kBody + c.tail);
        auto s  = scan(dir / "a.brec");
        bool ok = s.state == c.state && s.records == 4 && s.good == (kHead + kBody).size() && endsWithBrecEnd(dir / "a.brec") == c.ends;
        if (!ok) std::printf("    %s: state %d, %s\n", c.what, static_cast<int>(s.state), s.problem.c_str());
        CHECK(ok);
    }
    test::write(dir / "a.brec", kHead + kBody + rec(3, 80, R"({"lost":3})") + rec(4, 80, R"({"dropped":3,"offered":7})"));
    CHECK(scan(dir / "a.brec").state == State::complete);
    for (auto& head : {std::string("BREC2\n\0\0\0\2{}", 12), std::string("BREC1\n\0\0\0\2[]", 12), std::string("BREC1\n\x7f\0\0\2{}", 12)}) {
        test::write(dir / "a.brec", head + kBody);
        CHECK(scan(dir / "a.brec").state == State::notBrec);
    }
}

// A part of the file that the system does not let us read is not the end of the recording.
TEST(scan_read_error) {
    test::Folder dir;
    test::write(dir / "a.brec", kHead + kBody + rec(2, 90, "{\"a\":\"" + std::string(200000, 'x') + "\"}"));
    auto h = CreateFileW((dir / "a.brec").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE && LockFile(h, 100000, 0, 1000, 0));
    CHECK(scan(dir / "a.brec").state == State::unreadable);
    auto log = recover(dir.path);
    CHECK(log.size() == 1 && log[0].starts_with("! Cannot read"));
    CHECK(!fs::exists(dir / "a-recovered.brec") && !fs::exists(dir / ".recovered"));
    CloseHandle(h);
    CHECK(recover(dir.path).size() == 1 && scan(dir / "a-recovered.brec").records == 5); // at the next start
}

TEST(recovery) {
    test::Folder dir;
    auto         cut  = kWhole.substr(0, kWhole.size() - 10);
    auto         stop = kHead + kBody + rec(4, 70, R"({"dropped":0,"offered":4,"stop":"write-failed"})");
    auto half = kHead + kBody + rec(1, 90, "0123456789").substr(0, 12) + rec(4, 90, R"({"dropped":0,"offered":5,"stop":"write-failed"})");
    auto gap  = kHead + kBody + rec(3, 80, R"({"lost":3})");
    std::pair<char const*, std::string> const files[] = {{"cut", cut}, {"stop", stop}, {"half", half}, {"gap", gap}};
    for (auto& [name, data] : files) test::write(dir / (std::string(name) + ".brec"), data);
    test::write(dir / "whole.brec", kWhole);
    test::write(dir / "empty.brec", "");
    test::write(dir / "head.brec", kHead);
    test::write(dir.path / fs::path(L"\u3042-s1.brec"), cut);
    test::write(dir / "old-recovered.part", "left over");
    CHECK(recover(dir.path).size() == 7); // all but the whole one
    for (auto& [name, data] : files) {
        auto copy = dir / (std::string(name) + "-recovered.brec");
        auto s    = scan(copy);
        CHECK(s.state == State::limited && s.records == 4);
        CHECK(test::read(dir / (std::string(name) + ".brec")) == data);
        CHECK(test::read(copy).starts_with(kHead + kBody));
        CHECK(fs::last_write_time(copy) == fs::last_write_time(dir / (std::string(name) + ".brec")));
    }
    CHECK(test::read(dir / "cut-recovered.brec") == kHead + kBody + rec(4, 70, R"({"dropped":0,"limit":"recovered","offered":4})"));
    CHECK(test::read(dir / "gap-recovered.brec").ends_with(R"({"dropped":3,"limit":"recovered","offered":7})"));
    CHECK(scan(dir.path / fs::path(L"\u3042-s1-recovered.brec")).finished());
    for (auto name : {"whole-recovered.brec", "empty-recovered.brec", "head-recovered.brec", "old-recovered.part"}) CHECK(!fs::exists(dir / name));
    // Once per file: a copy that was deleted does not come back.
    fs::remove(dir / "cut-recovered.brec");
    CHECK(recover(dir.path).empty() && !fs::exists(dir / "cut-recovered.brec"));
    // Another file by that name is a new one.
    test::write(dir / "cut.brec", kHead + kBody);
    CHECK(recover(dir.path).size() == 1 && scan(dir / "cut-recovered.brec").records == 4);
}

TEST(recovery_obstacles) {
    test::Folder dir;
    auto         cut  = kHead + kBody;
    auto         copy = dir / "a-recovered.brec";
    test::write(dir / "a.brec", cut);
    { // no space
        auto log = recover(dir.path, ~0ull);
        CHECK(log.size() == 1 && log[0].find("disk space") != std::string::npos && !fs::exists(copy));
    }
    { // still being written
        std::ofstream held(dir / "a.brec", std::ios::binary | std::ios::app);
        CHECK(recover(dir.path).empty() && !fs::exists(copy));
    }
    { // a file by the copy's name
        test::write(copy, "mine");
        CHECK(recover(dir.path).empty() && test::read(copy) == "mine");
        fs::remove(copy);
    }
    { // another server is making the copy
        auto h = CreateFileW((dir / "a-recovered.part").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        CHECK(recover(dir.path).empty() && !fs::exists(copy));
        CloseHandle(h);
    }
    CHECK(recover(dir.path).size() == 1 && scan(copy).records == 4);
    CHECK(test::read(dir / "a.brec") == cut && !fs::exists(dir / "a-recovered.part"));
    CHECK(recover(dir / "missing").empty());
}

// Stopped at any moment, as by a server that stops again at once: nothing half-made stays, and the next start does it.
TEST(recovery_interrupted) {
    test::Folder dir;
    auto         data = kHead;
    for (std::uint32_t i = 0; i < 600; ++i) data += rec(1, i, std::string(65536, 'x'));
    test::write(dir / "a.brec", data);
    int interrupted = 0;
    for (auto wait : {0ms, 1ms, 3ms, 6ms, 10ms, 15ms, 25ms, 40ms}) {
        {
            Recovery r;
            r.start(dir.path, 0, [](bool, std::string const&) {});
            std::this_thread::sleep_for(wait);
        }
        CHECK(!fs::exists(dir / "a-recovered.part"));
        if (!fs::exists(dir / "a-recovered.brec")) {
            ++interrupted;
            CHECK(!fs::exists(dir / ".recovered/a.brec.json"));
            continue;
        }
        CHECK(scan(dir / "a-recovered.brec").records == 600);
        fs::remove(dir / "a-recovered.brec");
        fs::remove_all(dir / ".recovered");
    }
    CHECK(interrupted > 0);
    CHECK(recover(dir.path).size() == 1 && scan(dir / "a-recovered.brec").records == 600);
}

// What a failed write leaves behind is found and recovered.
TEST(recovery_after_failed_write) {
    test::Folder dir;
    auto         disk = std::make_shared<Disk>();
    disk->failWrite   = 6;
    auto r            = record(disk);
    for (int i = 0; i < 10; ++i) r->packet(Clock::now(), "0123456789");
    CHECK(r->finish({}).failed());
    test::write(dir / "a.brec", disk->data);
    CHECK(recover(dir.path).size() == 1 && scan(dir / "a-recovered.brec").records == 5);
}
