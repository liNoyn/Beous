// What runs by the clock besides recording: schedules, and the room the recordings take.

#include "mod/BeousMod.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <string>
#include <utility>

#include "ll/api/service/Bedrock.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/Level.h"

#include "storage/Storage.h"

namespace beous {

// Starts a session as the commands do. Returns why not, or nothing.
std::string BeousMod::beginSession(Session s) {
    if (mSessions.contains(lower(s.name))) return "it is already recording";
    int cameras = mMaxCameras - camerasInUse();
    if (s.kind == "grid") {
        auto split = autoSplit(s.area, cameras);
        if (!split.first) return "the area is too large for the cameras that are left (" + std::to_string(cameras) + ")";
        s.cellsX = split.first, s.cellsZ = split.second;
    } else if (cameras < 1) return "no camera is left";
    auto& slot = mSessions[lower(s.name)] = s;
    slot.id    = ++mSessionSeq;
    startCameras(slot);
    saveSessions();
    return {};
}

// Every second. What should be running follows from the clock and the players alone (scheduledDay); a recording
// someone started by hand under the same name is left alone.
void BeousMod::tickSchedules() {
    for (auto it = mSessions.begin(); it != mSessions.end();) { // its schedule was taken out of the config
        auto& s = it->second;
        if (s.scheduled.empty()
            || std::any_of(mSchedules.begin(), mSchedules.end(), [&](Schedule const& p) { return lower(p.name) == it->first; })) {
            ++it;
            continue;
        }
        getSelf().getLogger().info("{}: its schedule is gone, stopping", s.name);
        stopCameras(s, {});
        it = mSessions.erase(it);
        saveSessions();
    }
    if (mSchedules.empty()) return;
    auto    now  = Clock::now();
    auto    wall = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &wall);
    if (auto level = ll::service::getLevel())
        level->forEachPlayer([&](Player& p) {
            if (!isCameraConnection(p.getNetworkIdentifier().getHash())) mLastPlayer = now;
            return true;
        });
    for (auto& p : mSchedules) {
        auto day = scheduledDay(p, local);
        if (p.emptyMinutes && (mLastPlayer == Clock::time_point{} || now - mLastPlayer > std::chrono::minutes(p.emptyMinutes))) day.clear();
        auto it = mSessions.find(lower(p.name));
        if (it != mSessions.end()) {
            if (it->second.scheduled.empty() || !day.empty()) continue;
            getSelf().getLogger().info("{}: stopping as scheduled", p.name);
            stopCameras(it->second, {});
            mSessions.erase(it);
            saveSessions();
            continue;
        }
        auto& state = mScheduleStates[lower(p.name)];
        if (day.empty() || state.stopped == day || now < state.retryAt) continue;
        // The disk ran low and stopped everything: not before there is clearly more room.
        if (mFreeBytes < (static_cast<std::uint64_t>(mMinFreeMiB) << 20) / 4 * 5) continue;
        Session s;
        s.name = s.title = p.name;
        s.kind           = p.kind;
        s.dim            = p.dim;
        s.scheduled      = day;
        if (p.kind == "cam") {
            s.x = p.x, s.y = p.y, s.z = p.z, s.radius = p.radius;
            int cx = static_cast<int>(std::floor(p.x)) >> 4, cz = static_cast<int>(std::floor(p.z)) >> 4;
            s.area = AreaBounds{s.dim, cx - s.radius, cz - s.radius, cx + s.radius, cz + s.radius};
        } else
            s.area = AreaBounds{s.dim, std::min(p.x1, p.x2) >> 4, std::min(p.z1, p.z2) >> 4, std::max(p.x1, p.x2) >> 4, std::max(p.z1, p.z2) >> 4};
        getSelf().getLogger().info("{}: starting as scheduled", p.name);
        if (auto why = beginSession(std::move(s)); !why.empty()) {
            state.retryAt = now + std::chrono::minutes(5);
            getSelf().getLogger().warn("{}: cannot start as scheduled: {}. Trying again in 5 minutes", p.name, why);
        }
    }
}

// Finished recordings are packed (config "compress"), looked for once a minute. Once an hour, in a thread of its own: the limits keepDays and maxRecordingsGiB. Without autoDelete only a warning.
void BeousMod::tickStorage() {
    if (mCompress && Clock::now() >= mNextCompress && !mRecovery.running() && !mCompressor.running()) {
        mNextCompress = Clock::now() + std::chrono::minutes(1);
        mCompressor.start(mDir, static_cast<std::uint64_t>(mMinFreeMiB) << 20, [this](bool problem, std::string const& m) {
            if (problem) getSelf().getLogger().warn("{}", m);
            else getSelf().getLogger().info("{}", m);
        });
    }
    if (!mStorageRules.any()) return;
    if (mStorageRunning || Clock::now() < mNextStorage || mRecovery.running()) return;
    if (mStorageThread.joinable()) mStorageThread.join();
    mNextStorage    = Clock::now() + std::chrono::hours(1);
    mStorageRunning = true;
    mStorageThread  = std::thread([this, dir = mDir, rules = mStorageRules, remove = mAutoDelete] {
        auto& log = getSelf().getLogger();
        try {
            auto          plan  = planCleanup(listRecordings(dir), rules, std::filesystem::file_time_type::clock::now());
            std::uint64_t bytes = 0;
            for (auto& f : plan) {
                if (mStorageStop) break;
                if (!remove) bytes += f.size;
                else if (removeRecording(f)) log.info("Deleted {} ({} MiB): over the limits in config.json", utf8(f.path.filename()), f.size >> 20);
                else log.warn("{} is over the limits in config.json, but is in use", utf8(f.path.filename()));
            }
            // The same plan is reported once, not every hour.
            if (!remove && !plan.empty() && plan.size() != mStorageReported)
                log.warn("{} recordings ({} MiB) are over the limits in config.json. /beous storage lists them; nothing is deleted", plan.size(), bytes >> 20);
            if (!remove) mStorageReported = plan.size();
        } catch (std::exception const& e) {
            log.error("Cannot check the recordings folder: {}", e.what());
        }
        mStorageRunning = false;
    });
}

void BeousMod::stopStorage() {
    mCompressor.stop();
    mStorageStop = true;
    if (mStorageThread.joinable()) mStorageThread.join();
    mStorageStop = false;
}

} // namespace beous
