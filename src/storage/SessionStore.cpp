// sessions.json: the sessions to start again after the server restarts.

#include "mod/BeousMod.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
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
            {"part",   s.part                                                   }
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

void BeousMod::loadSessions() {
    auto file = getSelf().getModDir() / "sessions.json";
    if (!std::filesystem::exists(file)) return;
    try {
        std::ifstream in(file);
        for (auto& j : nlohmann::json::parse(in)) {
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
            mToRestore.push_back(s);
        }
    } catch (std::exception const& e) {
        getSelf().getLogger().error("Cannot read sessions.json: {}", e.what());
        return;
    }
}

} // namespace beous
