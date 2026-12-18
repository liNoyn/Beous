#include "recording/Schedule.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include "mod/Common.h"

namespace beous {

namespace {

constexpr int kFarthest = 30'000'000; // blocks

int clockTime(std::string const& text) { // "HH:MM"
    auto digit = [&](std::size_t i) { return text[i] >= '0' && text[i] <= '9' ? text[i] - '0' : 100; };
    int  h = 100, m = 100;
    if (text.size() == 5 && text[2] == ':') h = digit(0) * 10 + digit(1), m = digit(3) * 10 + digit(4);
    if (h > 23 || m > 59)
        throw std::runtime_error("\"" + text + "\" is not a time like 20:30");
    return h * 60 + m;
}

int whole(nlohmann::json const& j, int low, int high, char const* what) {
    if (!j.is_number_integer() || j.get<double>() < low || j.get<double>() > high)
        throw std::runtime_error(std::string(what) + " must be a whole number from " + std::to_string(low) + " to " + std::to_string(high));
    return j.get<int>();
}

Schedule readOne(nlohmann::json const& j) {
    if (!j.is_object()) throw std::runtime_error("it is not an object");
    Schedule s;
    s.name = j.at("name").get<std::string>();
    if (s.name.empty() || s.name.size() > 8
        || !std::all_of(s.name.begin(), s.name.end(), [](unsigned char c) { return c < 0x80 && (std::isalnum(c) || c == '_'); }))
        throw std::runtime_error("a name is up to 8 letters, digits or _");
    s.kind  = j.at("kind").get<std::string>();
    s.start = clockTime(j.at("start").get<std::string>());
    s.stop  = clockTime(j.at("stop").get<std::string>());
    if (j.contains("dimension")) s.dim = whole(j["dimension"], 0, 2, "\"dimension\"");
    if (j.contains("stopWhenEmptyMinutes")) s.emptyMinutes = whole(j["stopWhenEmptyMinutes"], 0, 1440, "\"stopWhenEmptyMinutes\"");
    if (s.kind == "cam") {
        auto& p = j.at("position");
        if (!p.is_array() || p.size() != 3) throw std::runtime_error("\"position\" is [x, y, z]");
        s.x = p[0].get<float>(), s.y = p[1].get<float>(), s.z = p[2].get<float>();
        if (!(std::abs(s.x) <= kFarthest) || !(std::abs(s.y) <= 4096) || !(std::abs(s.z) <= kFarthest))
            throw std::runtime_error("\"position\" is outside the world");
        if (j.contains("radius")) s.radius = whole(j["radius"], 2, 64, "\"radius\"");
    } else if (s.kind == "grid") {
        auto& a = j.at("area");
        if (!a.is_array() || a.size() != 4) throw std::runtime_error("\"area\" is [x1, z1, x2, z2]");
        int* to[] = {&s.x1, &s.z1, &s.x2, &s.z2};
        for (std::size_t i = 0; i < 4; ++i) *to[i] = whole(a[i], -kFarthest, kFarthest, "\"area\"");
    } else throw std::runtime_error("\"kind\" is \"cam\" or \"grid\"");
    if (j.contains("days")) {
        static constexpr char const* names[] = {"sun", "mon", "tue", "wed", "thu", "fri", "sat"};
        s.days                              = 0;
        for (auto& d : j["days"]) {
            auto day = lower(d.get<std::string>());
            auto it  = std::find(std::begin(names), std::end(names), day);
            if (it == std::end(names)) throw std::runtime_error("\"" + day + "\" is not a day (sun, mon, tue, wed, thu, fri, sat)");
            s.days |= 1u << (it - std::begin(names));
        }
        if (!s.days) throw std::runtime_error("\"days\" is empty");
    }
    return s;
}

std::string date(std::tm const& t) {
    char text[32];
    std::snprintf(text, sizeof(text), "%04d-%02d-%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
    return text;
}

} // namespace

std::vector<Schedule> readSchedules(nlohmann::json const& list, std::function<void(std::string const&)> const& warn) {
    std::vector<Schedule> all;
    if (!list.is_array()) {
        warn("it must be a list");
        return all;
    }
    int n = 0;
    for (auto& j : list) {
        ++n;
        try {
            auto s = readOne(j);
            if (std::any_of(all.begin(), all.end(), [&](auto const& o) { return lower(o.name) == lower(s.name); }))
                throw std::runtime_error("the name " + s.name + " is used twice");
            all.push_back(s);
        } catch (std::exception const& e) {
            warn("entry " + std::to_string(n) + " is not used: " + e.what());
        }
    }
    return all;
}

std::string scheduledDay(Schedule const& s, std::tm const& now) {
    int  minute = now.tm_hour * 60 + now.tm_min;
    auto on     = [&](int day) { return (s.days >> day & 1) != 0; };
    bool next   = s.stop <= s.start; // it ends on the day after (the same time: it runs for 24 hours)
    if (on(now.tm_wday) && minute >= s.start && (next || minute < s.stop)) return date(now);
    if (next && on((now.tm_wday + 6) % 7) && minute < s.stop) {
        auto before     = now;
        before.tm_mday -= 1;
        before.tm_hour  = 12; // away from the hour that daylight saving time skips or repeats
        before.tm_isdst = -1;
        std::mktime(&before);
        return date(before);
    }
    return {};
}

} // namespace beous
