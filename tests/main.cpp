// beous-tests [part of a name]: what can be tested without a server. See README.md, Building.

#include "Test.h"

#include <chrono>
#include <exception>
#include <string_view>

int main(int argc, char** argv) {
    std::string_view only = argc > 1 ? argv[1] : "";
    int              ran  = 0;
    for (auto& t : test::cases()) {
        if (std::string_view(t.name).find(only) == std::string_view::npos) continue;
        auto before = test::failures;
        auto start  = std::chrono::steady_clock::now();
        std::printf("%s\n", t.name);
        std::fflush(stdout);
        try {
            t.run();
        } catch (std::exception const& e) {
            test::check(false, e.what(), t.name, 0);
        }
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        std::printf("  %s (%lld ms)\n", test::failures == before ? "ok" : "FAILED", static_cast<long long>(ms));
        ++ran;
    }
    std::printf("%d tests, %d checks failed\n", ran, test::failures);
    return test::failures || !ran ? 1 : 0;
}
