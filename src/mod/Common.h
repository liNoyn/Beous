// Small things every part of Beous uses.

#pragma once

#include <cctype>
#include <chrono>
#include <ctime>
#include <string>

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

inline std::string stamp(char const* format, int later = 0) { // later: seconds from now
    auto    now = std::time(nullptr) + later;
    std::tm tm{};
    gmtime_s(&tm, &now);
    char buf[64];
    std::strftime(buf, sizeof(buf), format, &tm);
    return buf;
}

} // namespace beous
