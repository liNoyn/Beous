#include <windows.h>

#include <nlohmann/json.hpp>

#include "Test.h"

#include "recording/Brec.h"
#include "recording/Schedule.h"
#include "storage/Storage.h"

using namespace beous;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

// ------------------------------------------------------------------ schedules

static std::tm at(int year, int month, int day, int hour, int minute) {
    std::tm t{};
    t.tm_year = year - 1900, t.tm_mon = month - 1, t.tm_mday = day, t.tm_hour = hour, t.tm_min = minute, t.tm_isdst = -1;
    auto wanted = t;
    std::mktime(&t);
    wanted.tm_wday = t.tm_wday;
    return wanted;
}

TEST(schedule_clock) {
    Schedule s;
    s.start = 20 * 60, s.stop = 23 * 60;
    CHECK(scheduledDay(s, at(2026, 12, 18, 19, 59)).empty());
    CHECK(scheduledDay(s, at(2026, 12, 18, 20, 0)) == "2026-12-18");
    CHECK(scheduledDay(s, at(2026, 12, 18, 22, 59)) == "2026-12-18");
    CHECK(scheduledDay(s, at(2026, 12, 18, 23, 0)).empty());
    s.days = 1u << 5; // Friday: 2026-12-18 is one
    CHECK(!scheduledDay(s, at(2026, 12, 18, 21, 0)).empty() && scheduledDay(s, at(2026, 12, 19, 21, 0)).empty());

    s.start = 22 * 60, s.stop = 2 * 60; // over midnight, on Fridays
    CHECK(scheduledDay(s, at(2026, 12, 18, 23, 59)) == "2026-12-18");
    CHECK(scheduledDay(s, at(2026, 12, 19, 0, 0)) == "2026-12-18"); // the same recording
    CHECK(scheduledDay(s, at(2026, 12, 19, 1, 59)) == "2026-12-18");
    CHECK(scheduledDay(s, at(2026, 12, 19, 2, 0)).empty() && scheduledDay(s, at(2026, 12, 19, 23, 0)).empty());
    CHECK(scheduledDay(s, at(2026, 12, 18, 1, 0)).empty()); // Thursday's night
    s.days = 0x7f;
    CHECK(scheduledDay(s, at(2027, 1, 1, 0, 30)) == "2026-12-31" && scheduledDay(s, at(2028, 3, 1, 0, 30)) == "2028-02-29");

    s.start = s.stop = 6 * 60; // all day
    CHECK(scheduledDay(s, at(2026, 12, 18, 5, 59)) == "2026-12-17" && scheduledDay(s, at(2026, 12, 18, 6, 0)) == "2026-12-18");

    // A clock that is set back or forward only changes the answer.
    s.start = 20 * 60, s.stop = 23 * 60;
    CHECK(!scheduledDay(s, at(2026, 12, 18, 20, 30)).empty() && scheduledDay(s, at(2026, 12, 18, 19, 30)).empty());
    CHECK(scheduledDay(s, at(2026, 12, 18, 20, 30)) == "2026-12-18");
}

TEST(schedule_config) {
    std::vector<std::string> warnings;
    auto                     read = [&](char const* text) {
        warnings.clear();
        return readSchedules(nlohmann::json::parse(text), [&](std::string const& m) { warnings.push_back(m); });
    };
    auto good = read(R"([{"name":"night","kind":"cam","position":[1.5,100,-20],"radius":12,"start":"22:00","stop":"02:30","days":["Fri","sat"],"stopWhenEmptyMinutes":5},
                         {"name":"base","kind":"grid","area":[-100,0,200,300],"dimension":1,"start":"00:00","stop":"23:59"}])");
    CHECK(good.size() == 2 && warnings.empty());
    CHECK(good[0].start == 1320 && good[0].stop == 150 && good[0].days == ((1u << 5) | (1u << 6)) && good[0].z == -20 && good[0].emptyMinutes == 5);
    CHECK(good[1].x1 == -100 && good[1].z2 == 300 && good[1].dim == 1 && good[1].days == 0x7f);
    CHECK(read("{}").empty() && warnings.size() == 1);
    auto one = [](std::string const& change) {
        auto j = nlohmann::json::parse(R"({"name":"a","kind":"cam","position":[0,0,0],"start":"01:00","stop":"02:00"})");
        j.merge_patch(nlohmann::json::parse(change));
        return nlohmann::json::array({j, nlohmann::json::parse(R"({"name":"ok","kind":"cam","position":[0,0,0],"start":"01:00","stop":"02:00"})")}).dump();
    };
    for (auto change : {R"({"name":"../x"})", R"({"name":"toolongname"})", R"({"name":null})", R"({"name":"OK"})", R"({"kind":"player"})", R"({"position":[0,0]})",
                        R"({"position":[1e99,0,0]})", R"({"position":["a",0,0]})", R"({"radius":100000})", R"({"radius":2.5})", R"({"start":"24:00"})",
                        R"({"start":"1:00"})", R"({"start":100})", R"({"stop":"aa:bb"})", R"({"days":["someday"]})", R"({"days":[]})", R"({"dimension":7})"}) {
        auto list = read(one(change).c_str());
        CHECK(list.size() == 1 && warnings.size() == 1); // only the bad entry is left out
    }
}

// ------------------------------------------------------------------ storage

static void recording(test::Folder const& dir, std::string const& name, int daysOld, std::size_t size = 1000, bool whole = true) {
    auto data = std::string("BREC1\n\0\0\0\2{}", 12);
    data.resize(size, 'x');
    if (whole) data += makeBrecEnd(0, {});
    test::write(dir / name, data);
    fs::last_write_time(dir / name, fs::file_time_type::clock::now() - 24h * daysOld - 1h);
}

static std::string names(std::vector<StoredFile> const& files) {
    std::string all;
    for (auto& f : files) all += f.path.stem().string() + " ";
    return all;
}

TEST(storage_plan) {
    test::Folder dir;
    recording(dir, "a.brec", 40);
    recording(dir, "kept.brec", 35);
    test::write(dir / "kept.brec.keep", "");
    recording(dir, "cutoff.brec", 33, 1000, false);
    recording(dir, "b.brec", 20);
    recording(dir, "c.brec", 5);
    recording(dir, "today.brec", 0);
    test::write(dir / "other.zip", "x");
    auto files = listRecordings(dir.path);
    auto now   = fs::file_time_type::clock::now();
    auto plan  = [&](int days, std::uint64_t bytes) { return names(planCleanup(files, {days, bytes}, now)); };
    CHECK(names(files) == "a kept cutoff b c today ");
    CHECK(plan(0, 0).empty() && plan(30, 0) == "a " && plan(10, 0) == "a b " && plan(50, 0).empty());
    CHECK(plan(1, 0) == "a b c ");
    CHECK(plan(0, 1) == "a b c ");                             // never the protected ones, even when that is not enough
    CHECK(plan(0, files[0].size * 5) == "a " && plan(0, 1u << 30).empty()); // only as many as it takes
    CHECK(listRecordings(dir / "missing").empty());
    for (auto name : {"a", "kept", "cutoff", "b", "c", "today"}) CHECK(fs::exists(dir / (std::string(name) + ".brec"))); // a plan deletes nothing
}

TEST(storage_remove) {
    test::Folder dir;
    recording(dir, "a.brec", 40);
    auto file = listRecordings(dir.path).at(0);
    { // read by a converter
        std::ifstream open(dir / "a.brec", std::ios::binary);
        CHECK(!removeRecording(file) && fs::exists(dir / "a.brec"));
    }
    test::write(dir / "a.brec.keep", "");
    CHECK(!removeRecording(file) && fs::exists(dir / "a.brec"));
    fs::remove(dir / "a.brec.keep");
    recording(dir, "a.brec", 40, 2000); // another file by now
    CHECK(!removeRecording(file) && fs::exists(dir / "a.brec"));
    CHECK(removeRecording(listRecordings(dir.path).at(0)) && !fs::exists(dir / "a.brec"));
    CHECK(!removeRecording(file));
}
