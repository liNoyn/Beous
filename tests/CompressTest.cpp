#include <windows.h>

#include <random>

#include <zstd.h>

#include "Test.h"

#include "recording/Brec.h"
#include "recording/Recovery.h"
#include "storage/Compress.h"
#include "storage/Storage.h"

using namespace beous;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using State  = CompressResult::State;

static std::string recording(std::size_t size, bool whole = true) {
    std::mt19937 random(7);
    std::string  data("BREC1\n\0\0\0\2{}", 12);
    while (data.size() < size) data.append(random() % 40, static_cast<char>(random()));
    return whole ? data + makeBrecEnd(0, {}) : data;
}
static CompressResult compress(fs::path const& file, std::uint64_t keepFree = 0, bool stopped = false) {
    std::atomic<bool> stop{stopped};
    return compressRecording(file, keepFree, stop);
}
static std::string unpack(std::string const& packed) {
    std::string out(static_cast<std::size_t>(ZSTD_getFrameContentSize(packed.data(), packed.size())), '\0');
    auto        n = ZSTD_decompress(out.data(), out.size(), packed.data(), packed.size());
    return ZSTD_isError(n) ? "" : out;
}
static std::size_t count(fs::path const& dir) { return static_cast<std::size_t>(std::distance(fs::directory_iterator(dir), {})); }

TEST(compress_gives_back_the_same_file) {
    for (std::size_t size : {12u, 5000u, (1u << 20) - 23u, 1u << 20, 3u << 20, 5000001u}) { // around the block size, too
        test::Folder dir;
        auto         data = recording(size);
        test::write(dir / "a.brec", data);
        auto time = fs::file_time_type::clock::now() - 100h;
        fs::last_write_time(dir / "a.brec", time);
        auto r = compress(dir / "a.brec");
        CHECK(r.state == State::done && r.before == data.size() && r.after == fs::file_size(dir / "a.brec.zst"));
        CHECK(!fs::exists(dir / "a.brec") && count(dir.path) == 1);
        CHECK(unpack(test::read(dir / "a.brec.zst")) == data);
        CHECK(fs::last_write_time(dir / "a.brec.zst") == time);
    }
}

TEST(compress_leaves_what_it_should) {
    test::Folder dir;
    auto         data = recording(100000);
    test::write(dir / "cut.brec", recording(100000, false));
    CHECK(compress(dir / "cut.brec").state == State::skipped);
    test::write(dir / "kept.brec", data);
    test::write(dir / "kept.brec.keep", "");
    CHECK(compress(dir / "kept.brec").state == State::skipped);
    test::write(dir / "a.brec", data);
    {
        std::ofstream open(dir / "a.brec", std::ios::binary | std::ios::app); // still written
        CHECK(compress(dir / "a.brec").state == State::skipped);
    }
    CHECK(compress(dir / "missing.brec").state == State::skipped);
    CHECK(compress(dir / "a.brec", ~0ull).state == State::failed); // the disk is full
    CHECK(compress(dir / "a.brec", 0, true).state == State::stopped);
    CHECK(test::read(dir / "a.brec") == data && count(dir.path) == 4);
}

TEST(compress_while_read) {
    test::Folder dir;
    auto         data = recording(100000);
    test::write(dir / "a.brec", data);
    {
        std::ifstream open(dir / "a.brec", std::ios::binary); // by a converter
        auto          r = compress(dir / "a.brec");
        CHECK(r.state == State::skipped && r.after);
        CHECK(test::read(dir / "a.brec") == data && unpack(test::read(dir / "a.brec.zst")) == data);
    }
    CHECK(compress(dir / "a.brec").state == State::done && !fs::exists(dir / "a.brec"));
}

TEST(compress_never_trusts_another_file) {
    auto data = recording(100000), other = recording(90000);
    auto pack = [](std::string const& d) {
        std::string out(ZSTD_compressBound(d.size()), '\0');
        out.resize(ZSTD_compress(out.data(), out.size(), d.data(), d.size(), 3));
        return out;
    };
    auto good = pack(data);
    for (auto& there : {std::string(), std::string("x"), pack(other), good.substr(0, good.size() - 1), good + "x", good + good, pack(data + "x"), pack(data.substr(1))}) {
        test::Folder dir;
        test::write(dir / "a.brec", data);
        test::write(dir / "a.brec.zst", there);
        CHECK(compress(dir / "a.brec").state == State::failed);
        CHECK(test::read(dir / "a.brec") == data && test::read(dir / "a.brec.zst") == there);
    }
}

TEST(compress_folder) {
    test::Folder dir;
    auto         data = recording(100000);
    for (auto name : {"a.brec", "b.brec", "wanted.brec"}) test::write(dir / name, data);
    test::write(dir / "old.brec.zst.part", "left by a crash");
    test::write(dir / "bad.brec", data);
    test::write(dir / "bad.brec.zst", "x");
    fs::create_directories(dir.path / ".convert" / "requests");
    test::write(dir.path / ".convert" / "requests" / "1.json", R"({"version":1,"recording":"wanted.brec"})");
    test::write(dir.path / ".convert" / "requests" / "2.json", "{");
    std::vector<std::string> log;
    Compressor               c;
    auto                     pass = [&] {
        log.clear();
        c.start(dir.path, 0, [&](bool problem, std::string const& m) { log.push_back((problem ? "! " : "") + m); });
        while (c.running()) std::this_thread::sleep_for(1ms);
    };
    pass();
    CHECK(log.size() == 3 && log[2].starts_with("! Cannot compress bad.brec"));
    CHECK(fs::exists(dir / "a.brec.zst") && fs::exists(dir / "b.brec.zst") && !fs::exists(dir / "a.brec") && !fs::exists(dir / "b.brec"));
    CHECK(fs::exists(dir / "wanted.brec") && fs::exists(dir / "bad.brec") && !fs::exists(dir / "old.brec.zst.part"));
    pass();
    CHECK(log.empty()); // the bad one waits
    fs::remove(dir.path / ".convert" / "requests" / "1.json");
    pass();
    CHECK(log.size() == 1 && fs::exists(dir / "wanted.brec.zst"));
}

TEST(storage_knows_compressed) {
    test::Folder dir;
    auto         put = [&](char const* name, int days) {
        test::write(dir / name, recording(1000));
        fs::last_write_time(dir / name, fs::file_time_type::clock::now() - 24h * days - 1h);
        if (std::string(name) != "plain.brec") CHECK(compress(dir / name).state == State::done);
    };
    put("a.brec", 40), put("kept.brec", 39), put("plain.brec", 38);
    test::write(dir / "kept.brec.keep", ""); // marked after it was packed
    test::write(dir / "other.zst", "x");
    auto files = listRecordings(dir.path);
    CHECK(files.size() == 3 && files[0].path.filename() == "a.brec.zst" && !files[0].kept && files[1].kept);
    auto plan = planCleanup(files, {30, 0}, fs::file_time_type::clock::now());
    CHECK(plan.size() == 2 && removeRecording(plan[0]) && !fs::exists(dir / "a.brec.zst") && !removeRecording(files[1]));
}
