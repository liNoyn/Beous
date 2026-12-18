// A few lines of test framework: TEST registers a function, CHECK counts a failure and goes on.

#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

namespace test {

struct Case {
    char const*           name;
    std::function<void()> run;
};
inline std::vector<Case>& cases() {
    static std::vector<Case> all;
    return all;
}
inline int failures = 0;

struct Register {
    Register(char const* name, std::function<void()> run) { cases().push_back({name, std::move(run)}); }
};

inline void check(bool ok, char const* what, char const* file, int line) {
    if (ok) return;
    ++failures;
    std::printf("    FAILED %s:%d: %s\n", std::filesystem::path(file).filename().string().c_str(), line, what);
}

// An empty folder for one test, removed when it ends.
struct Folder {
    std::filesystem::path path;
    Folder() {
        static int n = 0;
        auto       id = std::to_string(std::filesystem::file_time_type::clock::now().time_since_epoch().count());
        path          = std::filesystem::temp_directory_path() / ("beous-tests-" + id + "-" + std::to_string(++n));
        std::filesystem::create_directories(path);
    }
    ~Folder() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
    Folder(Folder const&)            = delete;
    Folder& operator=(Folder const&) = delete;
    std::filesystem::path operator/(std::string const& name) const { return path / name; }
};

inline std::string read(std::filesystem::path const& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
inline void write(std::filesystem::path const& file, std::string const& data) { std::ofstream(file, std::ios::binary) << data; }

} // namespace test

#define TEST(name)                                                                                                     \
    static void           name();                                                                                      \
    static test::Register register_##name(#name, name);                                                                \
    static void           name()
#define CHECK(x) test::check(static_cast<bool>(x), #x, __FILE__, __LINE__)
