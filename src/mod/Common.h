// Small things every part of Beous uses.

#pragma once

#include <cctype>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <string>
#include <string_view>

namespace beous {

using Clock = std::chrono::steady_clock;

inline std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// At most `maxBytes` bytes of UTF-8 text, never cut inside a character: a cut one is not valid UTF-8 and
// nlohmann::json throws when it is dumped (the title goes into the recording and sessions.json).
inline std::string utf8Prefix(std::string const& s, std::size_t maxBytes) {
    if (s.size() <= maxBytes) return s;
    std::size_t end = maxBytes;
    while (end > 0 && (static_cast<unsigned char>(s[end]) & 0xC0) == 0x80) --end; // s[end]: first byte left out
    return s.substr(0, end);
}

// A path as UTF-8, for logs and JSON. path::string() throws for a name the system's code page does not have.
inline std::string utf8(std::filesystem::path const& path) {
    auto u = path.u8string();
    return {u.begin(), u.end()};
}

inline std::filesystem::path fromUtf8(std::string const& s) { return std::u8string(s.begin(), s.end()); }

// `text` as part of a file name: without what Windows does not allow there, or what would lead to another folder.
inline std::string fileNamePart(std::string const& text) {
    std::string out;
    for (char c : utf8Prefix(text, 64))
        out.push_back(static_cast<unsigned char>(c) < 0x20 || std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos ? '_' : c);
    return out;
}

inline std::string stamp(char const* format, int later = 0) { // later: seconds from now
    auto    now = std::time(nullptr) + later;
    std::tm tm{};
    gmtime_s(&tm, &now);
    char buf[64];
    std::strftime(buf, sizeof(buf), format, &tm);
    return buf;
}

} // namespace beous
