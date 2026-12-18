#include "Test.h"

#include "mod/Common.h"
#include "recording/Policy.h"

using namespace beous;
using namespace std::chrono_literals;

TEST(policy_split) {
    constexpr std::uint64_t day = 24ull * 60 * 60 * 1000;
    CHECK(!partIsOld(45 * day - 1, 0) && partIsOld(45 * day, 0));
    CHECK(!partIsOld(59999, 1) && partIsOld(60000, 1));
    CHECK(partIsOld(45 * day, 1 << 30)); // never later than the times allow
    CHECK(!partIsLarge(~0ull, 0) && !partIsLarge(89, 100) && partIsLarge(90, 100));
}

TEST(policy_retry) {
    Retry r;
    CHECK(r.ended(2min, false) == 0s);
    for (auto want : {10s, 20s, 40s, 80s, 160s, 300s, 300s}) CHECK(r.ended(5s, true) == want);
    CHECK(r.ended(5min, true) == 300s); // a disk that is too slow ends every part after a few minutes
    CHECK(r.ended(10min, true) == 10s);
    CHECK(r.ended(2min, false) == 0s && r.failures == 0);
    CHECK(r.ended(5s, false) == 10s); // a camera that cannot stay
}

TEST(file_names) {
    CHECK(fileNamePart("s1") == "s1");
    CHECK(fileNamePart("..\\..\\x/y:z") == ".._.._x_y_z");
    CHECK(fileNamePart("\xe3\x81\x82") == "\xe3\x81\x82");
    CHECK(utf8(fromUtf8("\xe3\x81\x82.brec")) == "\xe3\x81\x82.brec");
    CHECK(fileNamePart(std::string(63, 'a') + "\xe3\x81\x82").size() == 63);
}
