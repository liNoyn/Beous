#include "mod/BeousMod.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "ll/api/command/CommandHandle.h"
#include "ll/api/command/CommandRegistrar.h"
#include "mc/server/commands/CommandOrigin.h"
#include "mc/server/commands/CommandOutput.h"
#include "mc/server/commands/CommandPermissionLevel.h"

#include "recording/Packets.h"

namespace beous {

// ------------------------------------------------------------------ /beous

struct GridParam {
    std::string                        name;
    int                                x1, z1, x2, z2;
    ll::command::Optional<int>         tile;
};

struct CamParam {
    std::string                        name;
    float                              x, y, z;
    ll::command::Optional<int>         radius;
};

struct NameParam {
    std::string name;
};

struct TitleParam {
    std::string name;
    std::string title;
};

bool validName(std::string const& n) {
    if (n.empty() || n.size() > 8) return false;
    return std::all_of(n.begin(), n.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; });
}

struct Commands {
    static int dimOf(CommandOrigin const& origin) {
        auto* e = origin.getEntity();
        return e ? e->getDimensionId().mValue : 0;
    }

    static void registerAll(BeousMod& mod) {
        using namespace ll::command;
        auto& cmd = CommandRegistrar::getInstance(false).getOrCreateCommand(
            "beous",
            "Record replays inside BDS (virtual cameras, follow)",
            mod.mEveryone ? CommandPermissionLevel::Any : CommandPermissionLevel::GameDirectors
        );

        // /beous grid <name> <x1> <z1> <x2> <z2> [tile]
        cmd.overload<GridParam>()
            .text("grid")
            .required("name")
            .required("x1")
            .required("z1")
            .required("x2")
            .required("z2")
            .optional("tile")
            .execute([&mod](CommandOrigin const& origin, CommandOutput& output, GridParam const& p) {
                if (!validName(p.name)) {
                    output.error("A recording name is up to 8 letters, digits or _");
                    return;
                }
                BeousMod::Session s;
                s.name  = p.name;
                s.kind  = "grid";
                s.title = p.name;
                s.dim   = dimOf(origin);
                s.area  = AreaBounds{
                    s.dim,
                    std::min(p.x1, p.x2) >> 4,
                    std::min(p.z1, p.z2) >> 4,
                    std::max(p.x1, p.x2) >> 4,
                    std::max(p.z1, p.z2) >> 4
                };
                if (mod.mSessions.contains(lower(p.name))) {
                    output.error("{} is already recording", p.name);
                    return;
                }
                int freeCams = mod.mMaxCameras - mod.camerasInUse();
                std::pair<int, int> split{0, 0};
                if (p.tile) {
                    int tile = *p.tile.as_ptr();
                    if (tile < 2 || tile > BeousMod::kMaxTile) {
                        output.error("A cell is 2 to {} chunks (omit for automatic)", BeousMod::kMaxTile);
                        return;
                    }
                    split = BeousMod::cellsFor(s.area, tile);
                } else if (!(split = mod.autoSplit(s.area, freeCams)).first) {
                    output.error("The area is too large ({} cameras in total, {} left). Use a smaller area", mod.mMaxCameras, freeCams);
                    return;
                }
                std::tie(s.cellsX, s.cellsZ) = split;
                int cams = s.cellsX * s.cellsZ;
                if (cams > freeCams) {
                    output.error(
                        "This needs {} cameras ({} in total). Use larger cells or a smaller area",
                        mod.camerasInUse() + cams,
                        mod.mMaxCameras
                    );
                    return;
                }
                auto cells = mod.splitArea(s.area, s.cellsX, s.cellsZ);
                int  cw = 0, ch = 0, radius = 0;
                for (auto& c : cells)
                    cw = std::max(cw, c.x1 - c.x0 + 1), ch = std::max(ch, c.z1 - c.z0 + 1),
                    radius = std::max(radius, mod.cameraRadius(c.win.half()));
                auto& slot = mod.mSessions[lower(p.name)] = s;
                slot.id    = ++mod.mSessionSeq;
                mod.startCameras(slot);
                mod.saveSessions();
                output.success(
                    "{}: recording {}×{} chunks (x {} to {}, z {} to {}) with {} cameras ({}×{}); largest cell {}×{}, camera view distance {}",
                    p.name,
                    s.area.cx1 - s.area.cx0 + 1,
                    s.area.cz1 - s.area.cz0 + 1,
                    s.area.cx0 * 16,
                    s.area.cx1 * 16 + 15,
                    s.area.cz0 * 16,
                    s.area.cz1 * 16 + 15,
                    cams,
                    s.cellsX,
                    s.cellsZ,
                    cw,
                    ch,
                    radius
                );
            });

        // /beous cam <name> <x> <y> <z> [radius]: one fixed virtual camera
        cmd.overload<CamParam>()
            .text("cam")
            .required("name")
            .required("x")
            .required("y")
            .required("z")
            .optional("radius")
            .execute([&mod](CommandOrigin const& origin, CommandOutput& output, CamParam const& p) {
                if (!validName(p.name)) {
                    output.error("A recording name is up to 8 letters, digits or _");
                    return;
                }
                if (mod.mSessions.contains(lower(p.name))) {
                    output.error("{} is already recording", p.name);
                    return;
                }
                if (mod.camerasInUse() + 1 > mod.mMaxCameras) {
                    output.error("At most {} cameras in total", mod.mMaxCameras);
                    return;
                }
                BeousMod::Session s;
                s.name   = p.name;
                s.kind   = "cam";
                s.title  = p.name;
                s.dim    = dimOf(origin);
                s.x      = p.x;
                s.y      = p.y;
                s.z      = p.z;
                s.radius = std::clamp(p.radius ? *p.radius.as_ptr() : 8, 2, BeousMod::kMaxBigHalf);
                int cx = static_cast<int>(std::floor(p.x)) >> 4, cz = static_cast<int>(std::floor(p.z)) >> 4;
                s.area = AreaBounds{s.dim, cx - s.radius, cz - s.radius, cx + s.radius, cz + s.radius};
                auto& slot = mod.mSessions[lower(p.name)] = s;
                slot.id    = ++mod.mSessionSeq;
                mod.startCameras(slot);
                mod.saveSessions();
                output.success(
                    "{}: recording from a camera at ({}, {}, {}) (radius {} chunks, {}×{} chunk {})",
                    p.name,
                    p.x,
                    p.y,
                    p.z,
                    s.radius,
                    2 * s.radius + 1,
                    2 * s.radius + 1,
                    "square"
                );
            });

        // /beous player <player>: follow a player from their next login (or arrival from another server)
        cmd.overload<NameParam>().text("player").required("name").execute(
            [&mod](CommandOrigin const&, CommandOutput& output, NameParam const& p) {
                if (p.name.empty() || p.name.size() > 32) {
                    output.error("Invalid name");
                    return;
                }
                std::lock_guard lock(mod.mMutex);
                for (auto& [k, c] : mod.mConns)
                    if (c.recording && !c.group && lower(c.recording->player()) == lower(p.name)) {
                        output.error("{} is already recording", p.name);
                        return;
                    }
                mod.mArmed[lower(p.name)] = p.name;
                mod.updateActive();
                output.success("{} will be recorded from their next join on this server (transfers included)", p.name);
            }
        );

        // /beous stop <name|all>
        cmd.overload<NameParam>().text("stop").required("name").execute(
            [&mod](CommandOrigin const&, CommandOutput& output, NameParam const& p) {
                bool all  = lower(p.name) == "all";
                int  done = 0;
                for (auto it = mod.mSessions.begin(); it != mod.mSessions.end();) {
                    if (!all && it->first != lower(p.name)) {
                        ++it;
                        continue;
                    }
                    auto  end = mod.stopCameras(it->second, {});
                    auto& s   = it->second;
                    if (end.result && !end.result->complete()) output.error("{}: last part {}", s.name, end.result->text());
                    if (s.failed) output.error("{}: {} files could not be saved completely (see the log)", s.name, s.failed);
                    if (end.file && !end.result)
                        output.success("{}: stopped, the last file is still being written (the log says when it is saved)", s.name);
                    else if (s.files.empty()) output.error("{}: stopped, nothing was saved", s.name);
                    else output.success("{}: recording saved ({} files)", s.name, s.files.size());
                    it = mod.mSessions.erase(it);
                    ++done;
                }
                if (done) mod.saveSessions();
                std::vector<std::shared_ptr<Recording>> follows;
                {
                    std::lock_guard lock(mod.mMutex);
                    for (auto it = mod.mArmed.begin(); it != mod.mArmed.end();) {
                        if ((all || it->first == lower(p.name)) && !mod.mCamNames.contains(it->first)) {
                            output.success("Cancelled the follow recording of {}", it->second);
                            it = mod.mArmed.erase(it);
                            ++done;
                        } else ++it;
                    }
                    for (auto it = mod.mConns.begin(); it != mod.mConns.end();) {
                        auto& c = it->second;
                        if (c.recording && !c.group && (all || lower(c.recording->player()) == lower(p.name))) {
                            follows.push_back(c.recording);
                            it = mod.mConns.erase(it);
                        } else ++it;
                    }
                    mod.updateActive();
                }
                for (auto& rec : follows) {
                    auto file   = rec->path().filename().string();
                    auto result = mod.save(rec, {}, [&mod, file](Recording& r, SaveResult const& res) {
                        auto& log = mod.getSelf().getLogger();
                        if (res.complete()) log.info("{}: recording saved: {}", r.player(), file);
                        else log.error("{}: recording {}: {}", r.player(), res.text(), file);
                    });
                    if (!result) output.success("Follow recording stopped, still being written: {}", file);
                    else if (result->complete()) output.success("Follow recording saved: {}", file);
                    else output.error("Follow recording {}: {}", result->text(), file);
                    ++done;
                }
                if (!done) output.error("{} is not being recorded", p.name);
            }
        );

        // /beous title <name> <title>
        cmd.overload<TitleParam>().text("title").required("name").required("title").execute(
            [&mod](CommandOrigin const&, CommandOutput& output, TitleParam const& p) {
                auto it = mod.mSessions.find(lower(p.name));
                if (it == mod.mSessions.end()) {
                    output.error("{} is not being recorded", p.name);
                    return;
                }
                it->second.title = utf8Prefix(p.title, 64);
                if (it->second.group) {
                    it->second.group->title = it->second.title;
                    if (auto rec = it->second.group->rec)
                        rec->event(Clock::now(), nlohmann::json{{"e", "title"}, {"title", it->second.title}});
                }
                mod.saveSessions();
                output.success("{}: title set to \"{}\"", p.name, it->second.title);
            }
        );

        // /beous convert [name]: ask a converter watching the records folder for the newest part
        auto convert = [&mod](CommandOrigin const& origin, CommandOutput& output, std::string const& name) {

                std::vector<std::filesystem::path> files;
                std::error_code                    ec;
                for (auto& e : std::filesystem::directory_iterator(mod.mDir, ec))
                    if (e.path().extension() == ".brec"
                        && (name.empty() || lower(e.path().filename().string()).rfind(lower(name) + "-", 0) == 0))
                        files.push_back(e.path());
                std::erase_if(files, [&](auto const& f) {
                    for (auto& [k, s] : mod.mSessions)
                        if (s.group && s.group->rec && s.group->rec->path().filename() == f.filename()) return true;
                    return false;
                });
                if (files.empty()) {
                    output.error("No recording to convert (stop it first)");
                    return;
                }
                auto newest = *std::max_element(files.begin(), files.end(), [](auto const& a, auto const& b) {
                    std::error_code e1;
                    return std::filesystem::last_write_time(a, e1) < std::filesystem::last_write_time(b, e1);
                });
                auto dir = mod.mDir / ".convert" / "requests";
                std::filesystem::create_directories(dir, ec);
                // request file name: <13-digit ms>-<8 hex>
                auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::system_clock::now().time_since_epoch()
                )
                              .count();
                char hexId[9];
                std::snprintf(hexId, sizeof(hexId), "%08x", static_cast<unsigned>(std::random_device{}()));
                auto id = std::to_string(ms) + "-" + hexId;
                // Written beside it and renamed when complete: a converter watching the folder never reads half a file.
                auto file = dir / (id + ".json"), tmp = dir / (id + ".json.tmp");
                {
                    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                    out << nlohmann::json{
                        {"version",   1                                },
                        {"recording", newest.filename().string()       },
                        {"name",      newest.stem().string()           },
                        {"by",        origin.getName()                 }
                    }.dump();
                    if (!out.flush()) ec = std::make_error_code(std::errc::io_error);
                }
                if (!ec) std::filesystem::rename(tmp, file, ec);
                if (ec) {
                    std::error_code ignored;
                    std::filesystem::remove(tmp, ignored);
                    output.error("Cannot write the conversion request: {}", ec.message());
                    return;
                }
                output.success("Conversion requested: {} (if a converter is running, it writes the zip when done)", newest.filename().string());
        };
        cmd.overload().text("convert").execute([convert](CommandOrigin const& origin, CommandOutput& output) {
            convert(origin, output, {});
        });
        cmd.overload<NameParam>().text("convert").required("name").execute(
            [convert](CommandOrigin const& origin, CommandOutput& output, NameParam const& p) { convert(origin, output, p.name); }
        );

        // /beous list
        cmd.overload().text("list").execute([&mod](CommandOrigin const&, CommandOutput& output) {
            int n = 0;
            for (auto& [k, s] : mod.mSessions) {
                ++n;
                auto rec = s.group ? s.group->rec : nullptr;
                output.success(
                    "{} ({}, title \"{}\"): part {}, {} min, {:.1f} MB, {} saved",
                    s.name,
                    s.kind == "grid" ? "grid" : "cam",
                    s.title,
                    s.part,
                    rec ? rec->elapsedMs() / 60000 : 0,
                    rec ? rec->written() / 1048576.0 : 0.0,
                    s.files.size()
                );
                if (s.failed) output.success("  {} files could not be saved completely (see the log)", s.failed);
                if (!s.group) output.success("  not recording now: waiting to try again (see the log)");
            }
            {
                std::lock_guard lock(mod.mCamMutex);
                for (auto& c : mod.mCams) {
                    int granted = c.client->grantedRadius.load();
                    output.success(
                        "  camera {}: {} (view distance {}{})",
                        c.client->name(),
                        c.placed ? "recording" : c.client->spawned() ? "waiting for placement" : "connecting",
                        granted,
                        granted && granted < c.client->chunkRadius ? ", too small" : ""
                    );
                }
            }
            std::lock_guard lock(mod.mMutex);
            for (auto& [k, c] : mod.mConns)
                if (c.recording && !c.group) {
                    ++n;
                    output.success(
                        "follow: {} ({} min, {:.1f} MB)",
                        c.recording->player(),
                        c.recording->elapsedMs() / 60000,
                        c.recording->written() / 1048576.0
                    );
                }
            for (auto& [k, name] : mod.mArmed)
                if (!mod.mCamNames.contains(k)) {
                    ++n;
                    output.success("follow queued: {} (from their next join)", name);
                }
            if (!n) output.success("No recordings");
            // the converter's state (it writes it next to the recordings)
            try {
                auto file = mod.mDir / ".convert" / "status.json";
                if (std::filesystem::exists(file)) {
                    std::ifstream in(file);
                    auto          st  = nlohmann::json::parse(in);
                    auto          age = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::system_clock::now().time_since_epoch()
                               )
                                   .count()
                              - st.value("at", 0LL);
                    if (age > 120000) output.success("converter: seems stopped (last report {} min ago)", age / 60000);
                    else {
                        auto conv = st.value("converting", nlohmann::json());
                        output.success(
                            "converter: {}, {} queued{}",
                            conv.is_object() ? "converting " + conv.value("recording", std::string()) : std::string("idle"),
                            st.value("queue", nlohmann::json::array()).size(),
                            st.value("problem", nlohmann::json()).is_string() ? ", " + st["problem"].get<std::string>() : std::string()
                        );
                    }
                }
            } catch (...) {}
        });
    }
};

void BeousMod::registerCommand() { Commands::registerAll(*this); }

} // namespace beous
