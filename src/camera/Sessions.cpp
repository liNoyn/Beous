#include "mod/BeousMod.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "ll/api/service/Bedrock.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/Level.h"

namespace beous {

// ------------------------------------------------------------------ recording sessions (/beous grid, /beous cam)

// A session is what a person started with one command: an area (grid) or a fixed point (cam), filmed by virtual
// cameras into one recording at a time. It runs for days: every `rotateMinutes` (or when the file grows to
// `maxFileMiB`) the cameras log in again and a new part begins, so every file starts with a real game start.
// Sessions are kept in sessions.json and started again after the server restarts.

// The name alternates between parts ("a"/"b"): the previous part's camera may still be leaving when the next one
// logs in, and two players with one name would be mixed up.
std::string BeousMod::cameraName(Session const& s, int index) const {
    std::string part = (s.part % 2) ? "a" : "b";
    return s.kind == "cam" ? "Cam_" + s.name + part : "Cam_" + s.name + "_" + std::to_string(index) + part;
}

std::vector<BeousMod::Cell> BeousMod::splitArea(AreaBounds const& a, int nx, int nz) const {
    std::vector<Cell> cells;
    int const         w = a.cx1 - a.cx0 + 1, h = a.cz1 - a.cz0 + 1;
    nx = std::clamp(nx, 1, w), nz = std::clamp(nz, 1, h);
    int const inner = mInnerMargin < 0 ? mMargin : mInnerMargin;
    // Cell i spans [edge(i), edge(i + 1)): the edges rounded from equal parts.
    auto edge = [](int origin, int size, int parts, int i) { return origin + (2 * i * size + parts) / (2 * parts); };
    for (int j = 0; j < nz; ++j)
        for (int i = 0; i < nx; ++i) {
            Cell c{};
            c.x0 = edge(a.cx0, w, nx, i), c.x1 = edge(a.cx0, w, nx, i + 1) - 1;
            c.z0 = edge(a.cz0, h, nz, j), c.z1 = edge(a.cz0, h, nz, j + 1) - 1;
            c.cx = (c.x0 + c.x1) >> 1, c.cz = (c.z0 + c.z1) >> 1; // floor, also below 0
            c.win.hx  = std::max(c.cx - c.x0, c.x1 - c.cx) + 1;
            c.win.hz  = std::max(c.cz - c.z0, c.z1 - c.cz) + 1;
            c.win.mx0 = i > 0 ? inner : mMargin, c.win.mx1 = i + 1 < nx ? inner : mMargin;
            c.win.mz0 = j > 0 ? inner : mMargin, c.win.mz1 = j + 1 < nz ? inner : mMargin;
            cells.push_back(c);
        }
    return cells;
}

std::pair<int, int> BeousMod::autoSplit(AreaBounds const& a, int maxCams) const {
    int const w = a.cx1 - a.cx0 + 1, h = a.cz1 - a.cz0 + 1;
    std::pair<int, int> best{0, 0};
    long long           bestCost = 0;
    for (int nx = 1; nx <= std::min(maxCams, w); ++nx) {
        if ((w + nx - 1) / nx > kMaxTile) continue;
        for (int nz = 1; nx * nz <= maxCams && nz <= h; ++nz) {
            if ((h + nz - 1) / nz > kMaxTile) continue;
            constexpr long long kCameraCost = 256;
            long long           cost        = 0;
            for (auto& c : splitArea(a, nx, nz)) {
                auto const& v = c.win;
                cost += kCameraCost + (2LL * v.hx + 1 + v.mx0 + v.mx1) * (2LL * v.hz + 1 + v.mz0 + v.mz1);
            }
            if (!best.first || cost < bestCost || (cost == bestCost && nx * nz < best.first * best.second))
                best = {nx, nz}, bestCost = cost;
        }
    }
    return best;
}

// A box cut into views kLoaderTile wide.
std::vector<ChunkBox> loaderTilesOf(ChunkBox const& b, int side) {
    std::vector<ChunkBox> tiles;
    for (int x0 = b.x0; x0 <= b.x1; x0 += side)
        for (int z0 = b.z0; z0 <= b.z1; z0 += side)
            tiles.push_back({x0, z0, std::min(x0 + side - 1, b.x1), std::min(z0 + side - 1, b.z1)});
    return tiles;
}

void BeousMod::startCameras(Session& s) {
    auto group   = std::make_shared<Group>();
    group->name  = s.name;
    group->title = s.title;
    group->part  = s.part + 1;
    group->area  = s.area;
    struct Spot {
        std::string             name;
        float                   x, y, z;
        Window                  win;
        std::deque<ChunkBox>    loaderTiles;
        int                     radius;
    };
    std::vector<Spot> spots;
    if (s.kind == "grid") {
        auto cells = splitArea(s.area, s.cellsX, s.cellsZ);
        bool loaders = false;
        for (auto& c : cells) {
            spots.push_back(
                {cameraName(s, static_cast<int>(spots.size()) + 1), c.cx * 16 + 8.0f, 150.0f, c.cz * 16 + 8.0f, c.win, {},
                 cameraRadius(c.win.half())}
            );
            loaders = loaders || needsLoaders(c.win);
        }
        // One set of small views for the whole grid (its area and every camera's margin), each opened by the camera
        // nearest to it once that camera is placed: each camera loading its own rectangle and margin loaded the
        // chunks between two cameras twice or more (64x64 chunks in 16 cameras: 64 views, up to 4 cameras for a
        // chunk; until 2026-11-24). All of them opened by the first camera made the far cameras wait (2026-11-24).
        if (loaders && !cells.empty()) {
            ChunkBox b{INT_MAX, INT_MAX, INT_MIN, INT_MIN};
            for (auto& c : cells) {
                b.x0 = std::min(b.x0, c.cx - c.win.hx - c.win.mx0), b.x1 = std::max(b.x1, c.cx + c.win.hx + c.win.mx1);
                b.z0 = std::min(b.z0, c.cz - c.win.hz - c.win.mz0), b.z1 = std::max(b.z1, c.cz + c.win.hz + c.win.mz1);
            }
            for (auto& t : loaderTilesOf(b, kLoaderTile)) {
                std::size_t best = 0;
                long long   bestD = LLONG_MAX;
                for (std::size_t k = 0; k < cells.size(); ++k) {
                    long long dx = t.x0 + t.x1 - 2LL * cells[k].cx, dz = t.z0 + t.z1 - 2LL * cells[k].cz;
                    if (dx * dx + dz * dz < bestD) bestD = dx * dx + dz * dz, best = k;
                }
                spots[best].loaderTiles.push_back(t);
            }
        }
    } else {
        int    cx = static_cast<int>(std::floor(s.x)) >> 4, cz = static_cast<int>(std::floor(s.z)) >> 4;
        Window w{s.radius, s.radius, mMargin, mMargin, mMargin, mMargin};
        spots.push_back({cameraName(s, 1), s.x, s.y, s.z, w, {}, cameraRadius(s.radius)});
        if (needsLoaders(w))
            for (auto& t : loaderTilesOf({cx - w.hx - mMargin, cz - w.hz - mMargin, cx + w.hx + mMargin, cz + w.hz + mMargin}, kLoaderTile))
                spots[0].loaderTiles.push_back(t);
    }
    int radius = 0;
    for (auto& sp : spots) radius = std::max(radius, sp.radius);
    {
        // A part starts with the whole terrain (about 24 KiB a chunk): a large area's parts get room for twice that,
        // so that a part is not mostly its own start (129x129 chunks: 341 MB of terrain, 780 MiB a part).
        long long cells = s.kind == "grid"
                            ? static_cast<long long>(s.area.cx1 - s.area.cx0 + 1) * (s.area.cz1 - s.area.cz0 + 1)
                            : (2LL * s.radius + 1) * (2LL * s.radius + 1);
        auto base = static_cast<std::uint64_t>(mMaxFileMiB) << 20;
        auto want = static_cast<std::uint64_t>(cells) * (48u << 10);
        group->limitBytes = base ? std::max(base, want) : 0; // maxFileMiB 0: no limit
        if (base && want > base)
            getSelf().getLogger().info(
                "{}: large area, raising the size limit per part to {} MiB (configured: {} MiB)",
                s.name,
                group->limitBytes >> 20,
                mMaxFileMiB
            );
    }
    {
        // Chunks: each camera's view distance around it (and the grid's area). Centres: the cameras, and the origin the converter
        // also counts. The converter still grows the radius if a packet goes beyond this.
        long long x0 = 0, x1 = 0, z0 = 0, z1 = 0, cx0 = 0, cx1 = 0, cz0 = 0, cz1 = 0;
        bool      first = true;
        for (auto& sp : spots) {
            long long cx = static_cast<long long>(std::floor(sp.x)) >> 4, cz = static_cast<long long>(std::floor(sp.z)) >> 4;
            if (first) x0 = x1 = cx, z0 = z1 = cz, first = false;
            x0  = std::min(x0, cx - sp.radius), x1 = std::max(x1, cx + sp.radius);
            z0  = std::min(z0, cz - sp.radius), z1 = std::max(z1, cz + sp.radius);
            cx0 = std::min(cx0, cx), cx1 = std::max(cx1, cx), cz0 = std::min(cz0, cz), cz1 = std::max(cz1, cz);
        }
        if (s.kind == "grid") {
            x0 = std::min<long long>(x0, s.area.cx0), x1 = std::max<long long>(x1, s.area.cx1);
            z0 = std::min<long long>(z0, s.area.cz0), z1 = std::max<long long>(z1, s.area.cz1);
        }
        if (!first) {
            long long r = std::max({std::llabs(x0 - cx1), std::llabs(x1 - cx0), std::llabs(z0 - cz1), std::llabs(z1 - cz0)});
            group->archiveRadius = r > (INT_MAX / 32) ? -1 : static_cast<int>(r);
        }
    }
    s.group       = group;
    s.part        = group->part;
    s.partStarted = Clock::now();
    {
        std::lock_guard lock(mMutex);
        mGroups[lower(s.name)] = group;
        for (auto& sp : spots) {
            group->cams.push_back(sp.name);
            mGroupOfCam[lower(sp.name)] = group;
            mArmed[lower(sp.name)]      = sp.name;
            mCamNames.insert(lower(sp.name));
        }
        updateActive();
    }
    auto* logger = &getSelf().getLogger();
    int   proto  = mProtocol.load() ? mProtocol.load() : 2225;
    s.spots.clear();
    for (auto& sp : spots) {
        s.spots[lower(sp.name)] = {sp.x, sp.y, sp.z, sp.win, {sp.loaderTiles.begin(), sp.loaderTiles.end()}, sp.radius};
        auto client = std::make_shared<VirtualClient>(sp.name, proto, [logger](std::string const& m) {
            logger->info("Camera {}", m);
        });
        client->chunkRadius = sp.radius;
        std::lock_guard lock(mCamMutex);
        mPendingCams.push_back({client, sp.x, sp.y, sp.z, s.dim, sp.win, std::move(sp.loaderTiles), group, s.name});
        mPendingCount = static_cast<int>(mPendingCams.size());
    }
    logger->info("{}: starting part {} with {} cameras, asking for view distance {}", s.name, s.part, spots.size(), radius);
}

// Ends the current part: the recording is saved and the cameras leave.
BeousMod::PartEnd BeousMod::stopCameras(Session& s, std::string const& reason) {
    std::shared_ptr<Recording> rec;
    std::vector<std::string>   cams;
    if (s.group) { // cameras of this part that have not logged in yet never will
        std::lock_guard lock(mCamMutex);
        std::erase_if(mPendingCams, [&](PendingCam const& p) { return p.group == s.group; });
        mPendingCount = static_cast<int>(mPendingCams.size());
    }
    {
        std::lock_guard lock(mMutex);
        if (!s.group) return {};
        rec  = s.group->rec;
        cams = s.group->cams;
        for (auto& cam : cams) {
            mGroupOfCam.erase(lower(cam));
            mArmed.erase(lower(cam));
        }
        for (auto it = mConns.begin(); it != mConns.end();) {
            if (it->second.group != s.group) {
                ++it;
                continue;
            }
            mCamHashes.erase(it->first);
            mCamRids.erase(it->second.cameraRid);
            it = mConns.erase(it);
        }
        mGroups.erase(lower(s.name));
        updateActive();
    }
    PartEnd end;
    if (rec) end = savePart(s, s.part, rec, reason);
    if (auto level = ll::service::getLevel())
        for (auto& cam : cams)
            if (auto* pl = level->getPlayer(cam)) pl->disconnect("Recording finished");
    s.group.reset();
    return end;
}

// Ends a part's file, counts it and logs how it went, now or when it is written.
BeousMod::PartEnd BeousMod::savePart(Session& s, int part, std::shared_ptr<Recording> const& rec, std::string const& reason) {
    auto done = [this, id = s.id, name = s.name, part](Recording& r, SaveResult const& result) {
        auto  file = utf8(r.path().filename());
        auto& log  = getSelf().getLogger();
        if (result.failed()) log.error("{}: part {} {}: {}", name, part, result.text(), file);
        else if (!result.complete()) log.warn("{}: part {} {}: {}", name, part, result.text(), file);
        else log.info("{}: part {} saved: {}", name, part, file);
        auto it = mSessions.find(lower(name));
        if (it == mSessions.end() || it->second.id != id) return; // stopped since
        if (!result.complete()) it->second.lastEnd = "part " + std::to_string(part) + " " + result.text();
        if (result.failed()) ++it->second.failed;
        else it->second.files.push_back(file);
    };
    return {true, save(rec, reason, done)};
}

// First tick: sessions that were running when the server stopped start again (unless started anew meanwhile).
void BeousMod::restoreSessions() {
    for (auto& s : mToRestore) {
        if (mSessions.contains(lower(s.name))) continue;
        getSelf().getLogger().info("{}: resuming recording after the server restart", s.name);
        auto& slot = mSessions[lower(s.name)] = s;
        slot.id    = ++mSessionSeq;
        startCameras(slot);
    }
    mToRestore.clear();
    saveSessions();
}

// A grid camera other than the first that left (kicked, crashed) is started again into the same file, once its old
// player is gone, at most once a minute per camera. Until 2026-11-25 this split the recording and started all
// cameras again.
void BeousMod::restartLost(Session& s) {
    if (!s.group) return;
    std::vector<std::string> names;
    {
        std::lock_guard lock(mMutex);
        names = s.group->rejoin;
    }
    if (names.empty()) return;
    auto level = ll::service::getLevel();
    int  proto = mProtocol.load() ? mProtocol.load() : 2225;
    for (auto& name : names) {
        if (level && level->getPlayer(name)) continue; // still leaving
        {
            std::lock_guard lock(mCamMutex);
            bool there = std::any_of(mCams.begin(), mCams.end(), [&](Cam const& c) {
                return c.client->name() == name && !c.client->closed();
            }) || std::any_of(mPendingCams.begin(), mPendingCams.end(), [&](PendingCam const& p) {
                return p.client->name() == name;
            });
            if (there) continue;
        }
        auto spot = s.spots.find(lower(name));
        if (spot != s.spots.end() && Clock::now() - spot->second.restarted < std::chrono::minutes(1)) continue;
        {
            std::lock_guard lock(mMutex);
            std::erase(s.group->rejoin, name);
            if (spot == s.spots.end()) {
                s.group->lost = true; // nowhere to put it: split as before
                continue;
            }
            mArmed[lower(name)] = name;
            updateActive();
        }
        auto& sp     = spot->second;
        sp.restarted = Clock::now();
        auto* logger = &getSelf().getLogger();
        auto  client = std::make_shared<VirtualClient>(name, proto, [logger](std::string const& m) {
            logger->info("Camera {}", m);
        });
        client->chunkRadius = sp.radius;
        {
            std::lock_guard lock(mCamMutex);
            mPendingCams.push_back(
                {client, sp.x, sp.y, sp.z, s.dim, sp.win, {sp.loaderTiles.begin(), sp.loaderTiles.end()}, s.group, s.name}
            );
            mPendingCount = static_cast<int>(mPendingCams.size());
        }
        logger->warn("{}: camera {} left, adding it back to the same recording", s.name, name);
    }
}

// On the recordings' disk. The folder is made with the first recording: until then, the disk it will be on.
std::optional<std::uint64_t> BeousMod::freeSpace() const {
    std::error_code ec;
    auto            space = std::filesystem::space(mDir, ec);
    if (ec) space = std::filesystem::space(getSelf().getModDir(), ec);
    if (ec) return std::nullopt;
    return space.available;
}

// Every second: parts that are long or large enough, a disk that is nearly full, cameras that are gone.
void BeousMod::tickSessions() {
    if (!mRestored) {
        mRestored = true;
        restoreSessions();
    }
    {
        std::lock_guard lock(mCamMutex);
        auto before = mCams.size();
        std::erase_if(mCams, [](Cam const& c) { return c.client->closed(); });
        mCamCount = static_cast<int>(mCams.size());
        if (mCams.size() != before) {
            rebuildSquareViews();
            rebuildCamIndex();
        }
    }
    if (mSessions.empty() && !active() && mSchedules.empty()) return; // asking for the free space takes most of a ms
    auto free  = freeSpace();
    mFreeBytes = free.value_or(0);
    if (mSessions.empty() && !active()) return;
    if (free && *free < static_cast<std::uint64_t>(mMinFreeMiB) << 20) {
        getSelf().getLogger().error("Free disk space is below {} MiB, stopping all recordings", mMinFreeMiB);
        for (auto& [k, s] : mSessions) stopCameras(s, "disk-low");
        mSessions.clear();
        saveSessions();
        stopAll("disk-low", false); // follow recordings too
        return;
    }
    {
        // A follow recording that ended by itself cannot go on before the player joins again.
        std::lock_guard lock(mMutex);
        for (auto& [k, c] : mConns)
            if (c.recording && !c.group)
                if (auto result = c.recording->endedEarly())
                    getSelf().getLogger().error(
                        "{}: the recording stopped while they are still here, {}: {}",
                        c.recording->player(),
                        result->text(),
                        utf8(c.recording->path().filename())
                    );
    }
    if (auto waiting = gQueueBudget.used(); waiting >= (64u << 20) && Clock::now() - mWarnedQueue >= std::chrono::minutes(1)) {
        mWarnedQueue = Clock::now();
        getSelf().getLogger().warn("The disk is slower than the recordings: {} MiB are waiting to be written", waiting >> 20);
    }
    for (auto& [k, s] : mSessions) {
        if (!s.group) { // waiting to start again (below)
            if (Clock::now() < s.retryAt) continue;
            getSelf().getLogger().info("{}: trying again", s.name);
            startCameras(s);
            saveSessions();
            continue;
        }
        std::shared_ptr<Recording> rec;
        bool                       startFailed;
        {
            std::lock_guard lock(mMutex);
            rec         = s.group->rec;
            startFailed = s.group->startFailed && !rec;
        }
        if (startFailed || (rec && rec->stopped())) {
            // Ended by itself: a limit, a write error, the first camera gone, or no file at all. The cameras log in
            // again for the next part, at once only if this one lasted and the disk kept up (Retry).
            auto lasted = startFailed ? Clock::duration{} : Clock::now() - s.partStarted;
            bool bad    = rec && rec->state().diskTrouble();
            if (rec) getSelf().getLogger().info("{}: splitting the recording (writing stopped)", s.name);
            stopCameras(s, {});
            if (auto wait = s.retry.ended(lasted, bad); wait.count()) {
                s.retryAt = Clock::now() + wait;
                getSelf().getLogger().warn("{}: not recording, trying again in {} s", s.name, wait.count());
            } else startCameras(s);
            saveSessions();
            continue;
        }
        if (!rec) continue;
        restartLost(s);
        bool old   = partIsOld(rec->elapsedMs(), mRotateMinutes);
        bool large = partIsLarge(rec->written(), rec->limit());
        bool lost = false, missing = false;
        {
            std::lock_guard lock(mMutex);
            // not sooner than a minute into the part, so a camera that keeps failing does not split every second
            lost    = s.group->lost && Clock::now() - s.partStarted >= std::chrono::minutes(1);
            missing = !s.group->warnedMissing && s.group->joined < static_cast<int>(s.group->cams.size())
                   && Clock::now() - s.partStarted >= std::chrono::minutes(1);
            if (missing) s.group->warnedMissing = true;
            // Two minutes in, every chunk of a grid's area should be in the recording (cameras' windows, square or
            // round, must cover their cells). Checked once per part; a shortfall is only reported.
            if (s.kind == "grid" && !s.group->coverageChecked && Clock::now() - s.partStarted >= std::chrono::minutes(2)) {
                s.group->coverageChecked = true;
                int want = 0, have = 0;
                for (int x = s.area.cx0; x <= s.area.cx1; ++x)
                    for (int z = s.area.cz0; z <= s.area.cz1; ++z, ++want)
                        have += s.group->chunkOwner.contains(groupChunkKey(s.dim, x, z)) ? 1 : 0;
                if (have < want)
                    getSelf().getLogger().warn(
                        "{}: of {} chunks in the area, {} are not in the recording (view distance or square window may not be in effect)",
                        s.name,
                        want,
                        want - have
                    );
                else getSelf().getLogger().info("{}: all {} chunks of the area are in the recording", s.name, want);
            }
        }
        if (missing)
            getSelf().getLogger().warn(
                "{}: of {} cameras only {} joined (cells without a camera are not recorded)",
                s.name,
                s.group->cams.size(),
                s.group->joined
            );
        if (!old && !large && !lost) continue;
        getSelf().getLogger().info(
            "{}: splitting the recording ({})",
            s.name,
            old ? "time" : large ? "size" : "a camera left"
        );
        // A part that is only long or large keeps its cameras (see carryOver); anything else starts them again.
        if (!lost && carryOver(s)) {
            saveSessions();
            continue;
        }
        stopCameras(s, {});
        startCameras(s);
        saveSessions();
    }
}

} // namespace beous
