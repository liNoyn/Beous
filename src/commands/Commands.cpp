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
#include "mc/world/actor/Actor.h"

#include "commands/Text.h"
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

struct MarkParam {
    std::string name;
    std::string text;
};

double mib(std::uint64_t bytes) { return static_cast<double>(bytes) / (1u << 20); }
double gib(std::uint64_t bytes) { return static_cast<double>(bytes) / (1u << 30); }

struct TitleParam {
    std::string name;
    std::string title;
};

bool validName(std::string const& n) {
    if (n.empty() || n.size() > 8 || lower(n) == "all") return false; // "/beous stop all" means every recording
    return std::all_of(n.begin(), n.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; });
}

std::string resultText(SaveResult const& r) {
    if (r.complete()) return std::string{tr("saved")};
    if (!r.failed()) return fmt::format(fmt::runtime(tr("cut short ({}, {} records not written)")), r.reason, r.unwritten);
    return fmt::format(fmt::runtime(tr("NOT saved completely ({} at {}, only the first {} bytes are certain)")), r.reason, r.stage, r.flushed);
}

// The newest files of a folder of the conversions, 5 at most, and how many more there are. The names begin with the
// time. Files that cannot be read (half deleted, not ours) are passed over.
std::pair<std::vector<nlohmann::json>, std::size_t> newestJson(std::filesystem::path const& dir) {
    std::vector<std::filesystem::path> files;
    std::error_code                    ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == L".json") files.push_back(it->path());
    std::sort(files.rbegin(), files.rend());
    std::vector<nlohmann::json> found;
    std::size_t                 read = 0;
    for (; read < files.size() && found.size() < 5; ++read) {
        std::ifstream in(files[read], std::ios::binary);
        auto          j = nlohmann::json::parse(in, nullptr, false);
        if (j.is_object()) found.push_back(std::move(j));
    }
    return {std::move(found), files.size() - read};
}

// What is waiting for the converter, and what it has answered.
void listConversions(CommandOutput& output, std::filesystem::path const& dir) {
    auto text = [](nlohmann::json const& j, char const* key) {
        auto it = j.find(key);
        return it != j.end() && it->is_string() ? utf8Prefix(it->get<std::string>(), 200) : std::string("?");
    };
    auto [requests, moreRequests] = newestJson(dir / "requests");
    for (auto& j : requests)
        output.success(fmt::runtime(tr("waiting to be converted: {} (asked by {})")), text(j, "recording"), text(j, "by"));
    if (moreRequests) output.success(fmt::runtime(tr("  and {} older")), moreRequests);
    auto [results, moreResults] = newestJson(dir / "results");
    for (auto& j : results) {
        auto status = text(j, "status"), recording = text(j, "recording"), file = text(j, "output");
        if (status == "converted") output.success(fmt::runtime(tr("converted: {} -> {}")), recording, file);
        else if (status == "partial")
            output.success(fmt::runtime(tr("converted in part: {} -> {} ({})")), recording, file, text(j, "error"));
        else output.error(fmt::runtime(tr("not converted: {} ({})")), recording, text(j, "error"));
    }
    if (moreResults) output.success(fmt::runtime(tr("  and {} older")), moreResults);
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
            std::string{tr("Record replays inside BDS (virtual cameras, follow)")},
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
                    output.error(tr("A recording name is up to 8 letters, digits or _, and not \"all\""));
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
                    output.error(fmt::runtime(tr("{} is already recording")), p.name);
                    return;
                }
                int freeCams = mod.mMaxCameras - mod.camerasInUse();
                std::pair<int, int> split{0, 0};
                if (p.tile) {
                    int tile = *p.tile.as_ptr();
                    if (tile < 2 || tile > BeousMod::kMaxTile) {
                        output.error(fmt::runtime(tr("A cell is 2 to {} chunks (omit for automatic)")), BeousMod::kMaxTile);
                        return;
                    }
                    split = BeousMod::cellsFor(s.area, tile);
                } else if (!(split = mod.autoSplit(s.area, freeCams)).first) {
                    output.error(fmt::runtime(tr("The area is too large ({} cameras in total, {} left). Use a smaller area")), mod.mMaxCameras, freeCams);
                    return;
                }
                std::tie(s.cellsX, s.cellsZ) = split;
                int cams = s.cellsX * s.cellsZ;
                if (cams > freeCams) {
                    output.error(
                        fmt::runtime(tr("This needs {} cameras ({} in total). Use larger cells or a smaller area")),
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
                    fmt::runtime(tr("{}: recording {}×{} chunks (x {} to {}, z {} to {}) with {} cameras ({}×{}); largest cell {}×{}, camera view distance {}")),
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
                    output.error(tr("A recording name is up to 8 letters, digits or _, and not \"all\""));
                    return;
                }
                if (mod.mSessions.contains(lower(p.name))) {
                    output.error(fmt::runtime(tr("{} is already recording")), p.name);
                    return;
                }
                if (mod.camerasInUse() + 1 > mod.mMaxCameras) {
                    output.error(fmt::runtime(tr("At most {} cameras in total")), mod.mMaxCameras);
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
                    fmt::runtime(tr("{}: recording from a camera at ({}, {}, {}) (radius {} chunks, {}×{} chunk {})")),
                    p.name,
                    p.x,
                    p.y,
                    p.z,
                    s.radius,
                    2 * s.radius + 1,
                    2 * s.radius + 1,
                    tr("square")
                );
            });

        // /beous player <player>: follow a player from their next login (or arrival from another server)
        cmd.overload<NameParam>().text("player").required("name").execute(
            [&mod](CommandOrigin const&, CommandOutput& output, NameParam const& p) {
                if (p.name.empty() || p.name.size() > 32) {
                    output.error(tr("Invalid name"));
                    return;
                }
                std::lock_guard lock(mod.mMutex);
                for (auto& [k, c] : mod.mConns)
                    if (c.recording && !c.group && lower(c.recording->player()) == lower(p.name)) {
                        output.error(fmt::runtime(tr("{} is already recording")), p.name);
                        return;
                    }
                mod.mArmed[lower(p.name)] = p.name;
                mod.updateActive();
                output.success(fmt::runtime(tr("{} will be recorded from their next join on this server (transfers included)")), p.name);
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
                    if (!it->second.scheduled.empty()) mod.mScheduleStates[it->first].stopped = it->second.scheduled;
                    auto  end = mod.stopCameras(it->second, {});
                    auto& s   = it->second;
                    if (end.result && !end.result->complete()) output.error(fmt::runtime(tr("{}: last part {}")), s.name, resultText(*end.result));
                    if (s.failed) output.error(fmt::runtime(tr("{}: {} files could not be saved completely (see the log)")), s.name, s.failed);
                    if (end.file && !end.result)
                        output.success(fmt::runtime(tr("{}: stopped, the last file is still being written (the log says when it is saved)")), s.name);
                    else if (s.files.empty()) output.error(fmt::runtime(tr("{}: stopped, nothing was saved")), s.name);
                    else output.success(fmt::runtime(tr("{}: recording saved ({} files)")), s.name, s.files.size());
                    it = mod.mSessions.erase(it);
                    ++done;
                }
                if (done) mod.saveSessions();
                std::vector<std::shared_ptr<Recording>> follows;
                {
                    std::lock_guard lock(mod.mMutex);
                    for (auto it = mod.mArmed.begin(); it != mod.mArmed.end();) {
                        if ((all || it->first == lower(p.name)) && !mod.mCamNames.contains(it->first)) {
                            output.success(fmt::runtime(tr("Cancelled the follow recording of {}")), it->second);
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
                    auto file   = utf8(rec->path().filename());
                    auto result = mod.save(rec, {}, [&mod, file](Recording& r, SaveResult const& res) {
                        auto& log = mod.getSelf().getLogger();
                        if (res.complete()) log.info("{}: recording saved: {}", r.player(), file);
                        else log.error("{}: recording {}: {}", r.player(), res.text(), file);
                    });
                    if (!result) output.success(fmt::runtime(tr("Follow recording stopped, still being written: {}")), file);
                    else if (result->complete()) output.success(fmt::runtime(tr("Follow recording saved: {}")), file);
                    else output.error(fmt::runtime(tr("Follow recording {}: {}")), resultText(*result), file);
                    ++done;
                }
                if (!done) output.error(fmt::runtime(tr("{} is not being recorded")), p.name);
            }
        );

        // /beous title <name> <title>
        cmd.overload<TitleParam>().text("title").required("name").required("title").execute(
            [&mod](CommandOrigin const&, CommandOutput& output, TitleParam const& p) {
                auto it = mod.mSessions.find(lower(p.name));
                if (it == mod.mSessions.end()) {
                    output.error(fmt::runtime(tr("{} is not being recorded")), p.name);
                    return;
                }
                it->second.title = utf8Prefix(p.title, 64);
                if (it->second.group) {
                    it->second.group->title = it->second.title;
                    if (auto rec = it->second.group->rec)
                        rec->event(Clock::now(), nlohmann::json{{"e", "title"}, {"title", it->second.title}});
                }
                mod.saveSessions();
                output.success(fmt::runtime(tr("{}: title set to \"{}\"")), p.name, it->second.title);
            }
        );

        // /beous convert [name]: ask a converter watching the records folder for the newest part
        auto convert = [&mod](CommandOrigin const& origin, CommandOutput& output, std::string const& name) {

                std::vector<std::filesystem::path> files;
                std::error_code                    ec;
                for (auto& e : std::filesystem::directory_iterator(mod.mDir, ec))
                    if ((e.path().extension() == ".brec" || isCompressed(e.path()))
                        && (name.empty() || lower(utf8(e.path().filename())).rfind(lower(name) + "-", 0) == 0))
                        files.push_back(e.path());
                std::erase_if(files, [&](auto const& f) {
                    for (auto& [k, s] : mod.mSessions)
                        if (s.group && s.group->rec && s.group->rec->path().filename() == f.filename()) return true;
                    for (auto& s : mod.mSaving) // stopped, but not all written
                        if (s.rec->path().filename() == f.filename()) return true;
                    return false;
                });
                if (files.empty()) {
                    output.error(tr("No recording to convert (stop it first)"));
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
                        {"recording", utf8(newest.filename())       },
                        {"name",      utf8(isCompressed(newest) ? newest.stem().stem() : newest.stem())},
                        {"by",        origin.getName()                 }
                    }.dump();
                    if (!out.flush()) ec = std::make_error_code(std::errc::io_error);
                }
                if (!ec) std::filesystem::rename(tmp, file, ec);
                if (ec) {
                    std::error_code ignored;
                    std::filesystem::remove(tmp, ignored);
                    output.error(fmt::runtime(tr("Cannot write the conversion request: {}")), ec.message());
                    return;
                }
                output.success(fmt::runtime(tr("Conversion requested: {} (if a converter is running, it writes the zip when done)")), utf8(newest.filename()));
        };
        cmd.overload().text("convert").execute([convert](CommandOrigin const& origin, CommandOutput& output) {
            convert(origin, output, {});
        });
        cmd.overload<NameParam>().text("convert").required("name").execute(
            [convert](CommandOrigin const& origin, CommandOutput& output, NameParam const& p) { convert(origin, output, p.name); }
        );

        // /beous mark <name> <text>: a moment to find again later, in the recording and in markers.jsonl
        cmd.overload<MarkParam>().text("mark").required("name").required("text").execute(
            [&mod](CommandOrigin const& origin, CommandOutput& output, MarkParam const& p) {
                std::shared_ptr<Recording> rec;
                int                        part = 1;
                if (auto it = mod.mSessions.find(lower(p.name)); it != mod.mSessions.end() && it->second.group)
                    rec = it->second.group->rec, part = it->second.part;
                else {
                    std::lock_guard lock(mod.mMutex);
                    for (auto& [k, c] : mod.mConns)
                        if (c.recording && !c.group && lower(c.recording->player()) == lower(p.name)) rec = c.recording;
                }
                if (!rec || rec->stopped()) {
                    output.error(fmt::runtime(tr("{} is not being recorded")), p.name);
                    return;
                }
                nlohmann::json mark{
                    {"e",    "marker"                       },
                    {"text", utf8Prefix(p.text, 128)        },
                    {"by",   origin.getName()               },
                    {"at",   stamp("%Y-%m-%dT%H:%M:%SZ")    },
                    {"name", p.name                         },
                    {"part", part                           }
                };
                if (auto* e = origin.getEntity()) {
                    auto& pos         = e->getPosition();
                    mark["dimension"] = e->getDimensionId().mValue;
                    mark["position"]  = {pos.x, pos.y, pos.z};
                }
                auto ms = rec->elapsedMs();
                rec->event(Clock::now(), mark);
                // Beside the recordings, one line each: found without reading them, and across parts.
                mark.erase("e");
                mark["file"] = utf8(rec->path().filename());
                mark["ms"]   = ms;
                std::ofstream out(mod.mDir / "markers.jsonl", std::ios::binary | std::ios::app);
                out << mark.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) << "\n";
                if (!out.flush()) output.error(tr("Marked in the recording, but markers.jsonl cannot be written"));
                else output.success(fmt::runtime(tr("{}: marked at {}:{:02} of part {}")), p.name, ms / 60000, ms / 1000 % 60, part);
            }
        );

        // /beous storage: what the recordings take, and what the limits would remove
        cmd.overload().text("storage").execute([&mod](CommandOrigin const&, CommandOutput& output) {
            auto          files = listRecordings(mod.mDir);
            std::uint64_t bytes = 0;
            std::size_t   kept  = 0;
            for (auto& f : files) bytes += f.size, kept += f.kept;
            output.success(fmt::runtime(tr("{} recordings, {:.1f} GiB ({} marked to be kept); {:.1f} GiB free")), files.size(), gib(bytes), kept, gib(mod.freeSpace().value_or(0)));
            auto& rules = mod.mStorageRules;
            if (!rules.any()) {
                output.success(tr("No limits are set (keepDays, maxRecordingsGiB in config.json)"));
                return;
            }
            auto plan = planCleanup(files, rules, std::filesystem::file_time_type::clock::now());
            bytes     = 0;
            for (auto& f : plan) bytes += f.size;
            output.success(
                fmt::runtime(tr("{} are over the limits, {:.1f} GiB{}")),
                plan.size(),
                gib(bytes),
                plan.empty() ? "" : mod.mAutoDelete ? tr(": deleted within the hour") : tr(": nothing is deleted (autoDelete is off)")
            );
            for (std::size_t i = 0; i < plan.size() && i < 10; ++i)
                output.success(fmt::runtime(tr("  {} ({} MiB)")), utf8(plan[i].path.filename()), plan[i].size >> 20);
            if (plan.size() > 10) output.success(fmt::runtime(tr("  and {} more")), plan.size() - 10);
        });

        // /beous status: how Beous itself is doing
        cmd.overload().text("status").execute([&mod](CommandOrigin const&, CommandOutput& output) {
            auto server = mod.mServerTicks.summary(), own = mod.mOwnTicks.summary();
            output.success(fmt::runtime(tr("ticks (last minute): mean {:.1f} ms, p95 {:.1f}, p99 {:.1f}, longest {:.1f}")), server.mean, server.p95, server.p99, server.max);
            output.success(fmt::runtime(tr("Beous in them: mean {:.2f} ms, p95 {:.2f}, p99 {:.2f}, longest {:.2f}")), own.mean, own.p95, own.p99, own.max);
            auto sent = mod.mSendCount.load();
            output.success(fmt::runtime(tr("packets looked at: {}, {:.1f} us each")), sent, sent ? static_cast<double>(mod.mSendNanos.load()) / static_cast<double>(sent) / 1000 : 0.0);
            auto limit = gQueueBudget.limit.load();
            output.success(
                fmt::runtime(tr("waiting to be written: {:.1f} MiB (most {:.1f}, limit {})")),
                mib(gQueueBudget.used()),
                mib(gQueueBudget.peak()),
                limit ? std::to_string(limit >> 20) : std::string{tr("none")}
            );
            output.success(fmt::runtime(tr("disk: {:.1f} GiB free, recordings stop below {:.1f}")), gib(mod.freeSpace().value_or(0)), mod.mMinFreeMiB / 1024.0);
            for (auto& s : mod.mSaving)
                output.success(fmt::runtime(tr("being finished: {} ({:.1f} MiB to go)")), utf8(s.rec->path().filename()), mib(s.rec->queued()));
            if (mod.mRecovery.running()) output.success(tr("looking for recordings that were cut off"));
            if (mod.mCompressor.running()) output.success(tr("compressing finished recordings"));
            auto line = [&](std::string const& name, std::shared_ptr<Recording> const& rec) {
                auto delay = rec->delay();
                output.success(fmt::runtime(tr("{}: {:.1f} MiB waiting for {} ms (longest {} ms)")), name, mib(rec->queued()), delay.now.count(), delay.most.count());
            };
            for (auto& [k, s] : mod.mSessions) {
                if (s.group && s.group->rec) line(s.name, s.group->rec);
                else if (!s.group) {
                    auto left = std::chrono::duration_cast<std::chrono::seconds>(s.retryAt - Clock::now()).count();
                    output.success(fmt::runtime(tr("{}: not recording, trying again in {} s")), s.name, std::max<long long>(left, 0));
                }
                if (!s.lastEnd.empty()) output.success(fmt::runtime(tr("  last trouble: {}")), s.lastEnd);
            }
            for (auto& p : mod.mSchedules) {
                auto it = mod.mSessions.find(lower(p.name));
                output.success(fmt::runtime(tr("schedule {}: {:02}:{:02} to {:02}:{:02}, {}")), p.name, p.start / 60, p.start % 60, p.stop / 60, p.stop % 60,
                    it == mod.mSessions.end() ? tr("waiting") : it->second.scheduled.empty() ? tr("started by hand instead") : tr("recording"));
            }
            std::lock_guard lock(mod.mMutex);
            for (auto& [k, c] : mod.mConns)
                if (c.recording && !c.group) line(std::string{tr("follow ")} + c.recording->player(), c.recording);
        });

        // /beous list
        cmd.overload().text("list").execute([&mod](CommandOrigin const&, CommandOutput& output) {
            int n = 0;
            for (auto& [k, s] : mod.mSessions) {
                ++n;
                auto rec = s.group ? s.group->rec : nullptr;
                output.success(
                    fmt::runtime(tr("{} ({}, title \"{}\"): part {}, {} min, {:.1f} MB, {} saved")),
                    s.name,
                    s.kind == "grid" ? tr("grid") : tr("cam"),
                    s.title,
                    s.part,
                    rec ? rec->elapsedMs() / 60000 : 0,
                    rec ? rec->written() / 1048576.0 : 0.0,
                    s.files.size()
                );
                if (s.failed) output.success(fmt::runtime(tr("  {} files could not be saved completely (see the log)")), s.failed);
                if (!s.group) output.success(tr("  not recording now: waiting to try again (see the log)"));
            }
            {
                std::lock_guard lock(mod.mCamMutex);
                for (auto& c : mod.mCams) {
                    int granted = c.client->grantedRadius.load();
                    output.success(
                        fmt::runtime(tr("  camera {}: {} (view distance {}{})")),
                        c.client->name(),
                        c.placed ? tr("recording") : c.client->spawned() ? tr("waiting for placement") : tr("connecting"),
                        granted,
                        granted && granted < c.client->chunkRadius ? tr(", too small") : ""
                    );
                }
            }
            std::lock_guard lock(mod.mMutex);
            for (auto& [k, c] : mod.mConns)
                if (c.recording && !c.group) {
                    ++n;
                    output.success(
                        fmt::runtime(tr("follow: {} ({} min, {:.1f} MB{})")),
                        c.recording->player(),
                        c.recording->elapsedMs() / 60000,
                        c.recording->written() / 1048576.0,
                        c.recording->stopped() ? tr(", stopped early (see the log)") : ""
                    );
                }
            for (auto& [k, name] : mod.mArmed)
                if (!mod.mCamNames.contains(k)) {
                    ++n;
                    output.success(fmt::runtime(tr("follow queued: {} (from their next join)")), name);
                }
            if (!n) output.success(tr("No recordings"));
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
                    if (age > 120000) output.success(fmt::runtime(tr("converter: seems stopped (last report {} min ago)")), age / 60000);
                    else {
                        auto conv = st.value("converting", nlohmann::json());
                        output.success(
                            fmt::runtime(tr("converter: {}, {} queued{}")),
                            conv.is_object() ? std::string{tr("converting ")} + conv.value("recording", std::string()) : std::string{tr("idle")},
                            st.value("queue", nlohmann::json::array()).size(),
                            st.value("problem", nlohmann::json()).is_string() ? std::string{tr(", ")} + st["problem"].get<std::string>() : std::string()
                        );
                    }
                }
            } catch (...) {}
            listConversions(output, mod.mDir / ".convert");
        });
    }
};

void BeousMod::registerCommand() { Commands::registerAll(*this); }

} // namespace beous
