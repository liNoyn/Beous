// A Windows file handle that closes itself.

#pragma once

#include <filesystem>
#include <string_view>
#include <utility>

#include <windows.h>

namespace beous {

struct File {
    HANDLE h = INVALID_HANDLE_VALUE;
    File(std::filesystem::path const& path, DWORD access, DWORD share, DWORD how)
    : h(CreateFileW(path.c_str(), access, share, nullptr, how, FILE_ATTRIBUTE_NORMAL, nullptr)) {}
    File(File const&)            = delete;
    File& operator=(File const&) = delete;
    ~File() { close(); }
    void close() {
        if (*this) CloseHandle(std::exchange(h, INVALID_HANDLE_VALUE));
    }
    explicit operator bool() const { return h != INVALID_HANDLE_VALUE; }
    bool write(std::string_view d) const {
        DWORD n = 0;
        return WriteFile(h, d.data(), static_cast<DWORD>(d.size()), &n, nullptr) && n == d.size();
    }
    // Fills the buffer as far as the file goes. False: reading failed.
    bool read(char* to, std::size_t size, std::size_t& got) const {
        for (got = 0; got < size;) {
            DWORD n = 0;
            if (!ReadFile(h, to + got, static_cast<DWORD>(size - got), &n, nullptr)) return false;
            if (!n) break;
            got += n;
        }
        return true;
    }
};

} // namespace beous
