// sessions.json: the sessions to start again after the server restarts.

#include "mod/BeousMod.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <tuple>

#include <nlohmann/json.hpp>

namespace beous {

void BeousMod::saveSessions() {
    nlohmann::json list = nlohmann::json::array();
    for (auto& [k, s] : mSessions)
        list.push_back({
            {"name",   s.name                                                   },
            {"kind",   s.kind                                                   },
            {"title",  s.title                                                  },
            {"dim",    s.dim                                                    },
            {"area",   {s.area.cx0, s.area.cz0, s.area.cx1, s.area.cz1}         },
            {"cells",  {s.cellsX, s.cellsZ}                                     },
            {"pos",    {s.x, s.y, s.z}                                          },
            {"radius", s.radius                                                 },
            {"part",   s.part                                                   },
            {"scheduled", s.scheduled                                           }
        });
    try {
        // a crash while writing must not leave a broken file: write beside it, then replace
        auto file = getSelf().getModDir() / "sessions.json", tmp = getSelf().getModDir() / "sessions.json.tmp";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            out << list.dump(2);
            if (!out.flush()) throw std::runtime_error("write");
        }
        std::filesystem::rename(tmp, file);
    } catch (...) {
        getSelf().getLogger().error("Cannot write sessions.json (recording will not resume after a restart)");
    }
}

// What the commands would not have allowed: such a session is not started.
static char const* wrong(BeousMod::Session const& s) {
    if (fileNamePart(s.name) != s.name || s.name.empty() || s.name.size() > 8) return "its name";
    if (s.kind != "grid" && s.kind != "cam") return "its kind";
    if (s.dim < 0 || s.dim > 2) return "its dimension";
    if (!std::isfinite(s.x) || !std::isfinite(s.y) || !std::isfinite(s.z)) return "its position";
    if (s.part < 0 || s.radius < 2 || s.radius > BeousMod::kMaxBigHalf) return "its radius or part";
    long long w = static_cast<long long>(s.area.cx1) - s.area.cx0 + 1, h = static_cast<long long>(s.area.cz1) - s.area.cz0 + 1;
    if (w < 1 || h < 1 || s.cellsX < 1 || s.cellsZ < 1 || s.cellsX > 64 || s.cellsZ > 64) return "its area";
    if (s.kind == "grid" && ((w - 1) / s.cellsX >= BeousMod::kMaxTile || (h - 1) / s.cellsZ >= BeousMod::kMaxTile)) return "its area";
    return nullptr;
}

void BeousMod::loadSessions() {
    auto file = getSelf().getModDir() / "sessions.json";
    if (!std::filesystem::exists(file)) return;
    // One entry that cannot be used costs only itself. The file is written anew at once, so a copy of it is kept.
    auto broken = [&](std::string const& why) {
        auto            copy = getSelf().getModDir() / "sessions.json.broken";
        std::error_code ec;
        std::filesystem::copy_file(file, copy, std::filesystem::copy_options::overwrite_existing, ec);
        getSelf().getLogger().error("sessions.json: {}; a copy of the file is in sessions.json.broken", why);
    };
    nlohmann::json list;
    {
        std::ifstream in(file);
        list = nlohmann::json::parse(in, nullptr, false);
    }
    if (!list.is_array()) {
        broken("cannot be read, nothing is resumed");
        return;
    }
    for (auto& j : list) {
        try {
            Session s;
            s.name   = j.at("name").get<std::string>();
            s.kind   = j.at("kind").get<std::string>();
            s.title  = j.value("title", s.name);
            s.dim    = j.value("dim", 0);
            auto a   = j.at("area");
            s.area   = AreaBounds{s.dim, a[0].get<int>(), a[1].get<int>(), a[2].get<int>(), a[3].get<int>()};
            if (j.contains("cells")) {
                s.cellsX = j["cells"][0].get<int>(), s.cellsZ = j["cells"][1].get<int>();
            } else { // before 2026-11-24: square cells of "tile" chunks
                std::tie(s.cellsX, s.cellsZ) = cellsFor(s.area, std::max(2, j.value("tile", 16)));
            }
            auto p   = j.at("pos");
            s.x      = p[0].get<float>();
            s.y      = p[1].get<float>();
            s.z      = p[2].get<float>();
            s.radius = j.value("radius", 8);
            s.part   = j.value("part", 0);
            s.scheduled = j.value("scheduled", "");
            if (auto why = wrong(s)) throw std::runtime_error(why);
            mToRestore.push_back(s);
        } catch (std::exception const& e) {
            broken("a recording cannot be resumed (" + std::string(e.what()) + ")");
        }
    }
}

} // namespace beous
