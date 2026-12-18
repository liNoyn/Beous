#include "recording/Brec.h"

#include <algorithm>
#include <fstream>
#include <system_error>

#include <nlohmann/json.hpp>

#include "recording/Packets.h"

namespace beous {

namespace {

using Json = nlohmann::json;

std::uint32_t be32(char const* s) {
    auto p = reinterpret_cast<unsigned char const*>(s);
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16)
         | (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
}

// An object, or a discarded value.
Json object(std::string_view text) {
    auto j = Json::parse(text, nullptr, false);
    return j.is_object() ? j : Json(Json::value_t::discarded);
}

// Not negative, not a fraction.
std::optional<std::uint64_t> count(Json const& j, char const* key) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_number_unsigned()) return std::nullopt;
    return it->get<std::uint64_t>();
}

// A valid END at the very end of the file, found by reading only its last bytes.
struct Tail {
    bool                   read = false;
    std::uint64_t          at   = 0; // where END starts
    std::optional<BrecEnd> end;
};
Tail readTail(std::filesystem::path const& file) {
    Tail          t;
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    auto          size = static_cast<std::streamoff>(in.tellg());
    if (!in || size < 0) return t;
    std::string bytes(static_cast<std::size_t>(std::min<std::streamoff>(size, 4096)), '\0');
    in.seekg(size - static_cast<std::streamoff>(bytes.size()));
    if (!in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) return t;
    t.read = true;
    for (std::size_t at = 0; at + 9 <= bytes.size() && !t.end; ++at) {
        if (bytes[at] != 4 || be32(bytes.data() + at + 5) != bytes.size() - at - 9) continue;
        t.end = parseBrecEnd(std::string_view(bytes).substr(at + 9));
        t.at  = static_cast<std::uint64_t>(size) - bytes.size() + at;
    }
    return t;
}

} // namespace

std::optional<BrecEnd> parseBrecEnd(std::string_view body) {
    auto j = object(body);
    if (j.is_discarded()) return std::nullopt;
    auto offered = count(j, "offered"), dropped = count(j, "dropped");
    if (!offered || !dropped || *dropped > *offered) return std::nullopt;
    BrecEnd end{*offered, *dropped, {}, {}};
    for (auto [key, to] : {std::pair{"limit", &end.limit}, std::pair{"stop", &end.stop}}) {
        auto it = j.find(key);
        if (it == j.end()) continue;
        if (!it->is_string() || it->get_ref<std::string const&>().empty()) return std::nullopt;
        *to = it->get<std::string>();
    }
    return end;
}

std::string makeBrecEnd(std::uint32_t ms, BrecEnd const& end) {
    Json j{{"offered", end.offered}, {"dropped", end.dropped}};
    if (!end.stop.empty()) j["stop"] = end.stop;
    else if (!end.limit.empty()) j["limit"] = end.limit;
    auto        body = j.dump();
    std::string rec;
    rec.push_back(4);
    putBE32(rec, ms);
    putBE32(rec, static_cast<std::uint32_t>(body.size()));
    return rec + body;
}

std::optional<bool> endsWithBrecEnd(std::filesystem::path const& file) {
    auto tail = readTail(file);
    if (!tail.read) return std::nullopt;
    return tail.end && tail.end->stop.empty();
}

BrecScan scanBrec(std::filesystem::path const& file, std::atomic<bool> const& stop) {
    using State = BrecScan::State;
    BrecScan        s;
    std::error_code ec;
    s.size = std::filesystem::file_size(file, ec);
    std::ifstream in;
    if (!ec) in.open(file, std::ios::binary);
    auto ended = [&](State state, std::string problem = {}) {
        s.state = state;
        if (!problem.empty()) s.problem = problem + " at byte " + std::to_string(s.good);
        return s;
    };
    if (ec || !in) return ended(State::unreadable, "cannot open the file");
    char h[10];
    if (s.size < 10) return ended(State::notBrec, "no header");
    if (!in.read(h, 10)) return ended(State::unreadable, "reading failed");
    auto length = be32(h + 6);
    if (std::string_view(h, 6) != "BREC1\n" || length > kMaxBrecHeader || 10ull + length > s.size)
        return ended(State::notBrec, "no header");
    std::string text(length, '\0');
    if (!in.read(text.data(), length)) return ended(State::unreadable, "reading failed");
    if (object(text).is_discarded()) return ended(State::notBrec, "a broken header");
    s.good = 10ull + length;
    // Half a record with END after it would take END's bytes for its own: no record may reach into an END that says
    // writing failed.
    auto tail   = readTail(file);
    auto broken = tail.end && !tail.end->stop.empty() ? tail.at : s.size;
    for (;;) {
        if (stop) return ended(State::stopped);
        if (s.good == s.size) return ended(State::cut, "no END");
        if (s.good + 9 > s.size) return ended(State::cut, "an unfinished record");
        if (!in.read(h, 9)) return ended(State::unreadable, "reading failed");
        auto kind = static_cast<unsigned char>(h[0]);
        auto ms   = be32(h + 1);
        auto body = be32(h + 5);
        auto next = s.good + 9 + body;
        if (kind < 1 || kind > 4) return ended(State::damaged, "an unknown record");
        if (body > kMaxBrecRecord) return ended(State::damaged, "a record that is too long");
        if (ms < s.lastMs) return ended(State::damaged, "a time that goes backwards");
        if (next > s.size) return ended(State::cut, "an unfinished record");
        if (kind != 4 && next > broken) return ended(State::damaged, "half a record (writing failed)");
        if (kind == 1) {
            if (!body) return ended(State::damaged, "an empty packet");
            if (!in.seekg(body, std::ios::cur)) return ended(State::unreadable, "reading failed");
        } else {
            text.resize(body);
            if (!in.read(text.data(), body)) return ended(State::unreadable, "reading failed");
        }
        if (kind == 4) {
            auto end = parseBrecEnd(text);
            if (!end) return ended(State::damaged, "a broken END");
            if (next != s.size) return ended(State::damaged, "data after END");
            if (!end->stop.empty()) return ended(State::writeFailed, "writing failed (" + end->stop + ")");
            if (end->offered != s.records + s.lost || end->dropped != s.lost)
                return ended(State::damaged, "an END that does not match the records");
            return ended(end->limit.empty() ? State::complete : State::limited);
        }
        if (kind != 1) {
            auto j = object(text);
            if (j.is_discarded()) return ended(State::damaged, "a broken event");
            if (kind == 3) { // Beous writes none; other recorders of this format do
                auto lost = count(j, "lost");
                if (!lost || !*lost) return ended(State::damaged, "a broken GAP");
                s.lost += *lost;
            }
        }
        if (kind != 3) ++s.records;
        s.lastMs = ms;
        s.good   = next;
    }
}

} // namespace beous
