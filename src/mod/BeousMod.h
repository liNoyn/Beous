#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "ll/api/command/CommandHandle.h"
#include "ll/api/event/ListenerBase.h"
#include "ll/api/mod/NativeMod.h"
#include "mc/network/NetworkIdentifier.h"
#include "mc/network/Packet.h"
#include "mc/server/ServerPlayer.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/chunk/ChunkViewSource.h"

#include "camera/VirtualClient.h"
#include "camera/Window.h"
#include "mod/Common.h"
#include "mod/Meter.h"
#include "recording/Connection.h"
#include "recording/Recording.h"
#include "recording/Recovery.h"
#include "recording/Schedule.h"
#include "recording/TerrainFill.h"
#include "storage/Compress.h"
#include "storage/Storage.h"

namespace beous {

class BeousMod {
public:
    // The largest half side of one /beous cam (129x129 chunks).
    static constexpr int kMaxBigHalf = 64;
    // The largest grid cell, in chunks.
    static constexpr int kMaxTile = 48;
    // The largest view distance BDS gives a camera (BeousCameraRadiusHook): cameraRadius(kMaxBigHalf) and room.
    static constexpr int kMaxGrantedRadius = 96;

    static BeousMod& getInstance() {
        static auto* instance = new BeousMod;
        return *instance;
    }
    BeousMod() : mSelf(*ll::mod::NativeMod::current()) {}
    [[nodiscard]] ll::mod::NativeMod& getSelf() const { return mSelf; }

    bool load() { return true; }
    bool enable();
    bool disable();

    // hooks
    // true: the packet answers our own terrain request; it is recorded and must not reach the client
    bool onSend(NetworkIdentifier const& id, Packet const& packet, std::string const& data);
    void onReceiveRaw(std::string& data);
    bool takeInjected(void const* peer, std::string& out);
    [[nodiscard]] bool hasInjected() const { return mInjectCount.load(std::memory_order_relaxed) > 0; }
    void onAuthInput(NetworkIdentifier const& id, Packet const& packet);
    void onDisconnect(NetworkIdentifier const& id);

    [[nodiscard]] bool active() const { return mActive.load(std::memory_order_relaxed); }
    [[nodiscard]] bool armed() const { return mArmedCount.load(std::memory_order_relaxed) > 0; }
    [[nodiscard]] bool liveAreas() const { return mLiveAreas.load(std::memory_order_relaxed) > 0; }
    // Dimension::sendPacketForEntity / sendPacketForPosition: BDS hands out a packet about something at (bx, bz)
    // to whoever can see it. Recorded here, before the recipients are chosen (nobody near, or the actor itself
    // excluded, still counts).
    void onBroadcast(int dimId, int bx, int bz, std::uint64_t actorRid, Packet const& packet);

    // What the send hook spent on recording and hiding cameras.
    std::atomic<std::uint64_t> mSendNanos{0}, mSendCount{0};

private:
    void readConfig();
    void registerCommand();
    void onConnect(NetworkIdentifier const& id, std::string const& name, std::uint64_t rid);
    void updateActive(); // mMutex held
    std::shared_ptr<Recording> start(std::string const& name, Pending& pending, Group const* group = nullptr);
    void stopAll(std::string const& reason, bool wait = true); // wait: until every file is written
    void onTick();
    bool captureArea(std::uint64_t key, int pid, std::string const& data, Clock::time_point now);
    bool groupAccept(Conn& c, std::uint64_t key, int pid, std::string const& data, Clock::time_point now);
    void syncActors(Clock::time_point now);
    void placeBeforeJoin(ServerPlayer& player);
    void captureActor(std::uint64_t key, std::uint64_t rid, std::string const& data, Clock::time_point now);

    ll::mod::NativeMod&                     mSelf;
    std::string                             mServer = "bds";
    bool                                    mFillTest = false;
    bool                                    mRecover  = true; // config "recover"
    Recovery                                mRecovery;
    bool                                    mEveryone = false; // config "everyoneCanUse": /beous for every player, not only OPs
    std::filesystem::path                   mDir;
    std::mutex                              mMutex;
    std::unordered_map<std::uint64_t, Conn> mConns;
    std::unordered_map<std::string, std::string> mArmed; // lower(name) -> name as typed
    std::atomic<bool>                       mActive{false};
    std::atomic<int>                        mArmedCount{0};
    std::atomic<int>                        mProtocol{0}; // from the last RequestNetworkSettings
    std::atomic<std::uint64_t>              mForcedCache{0};
    struct Cam {
        std::shared_ptr<VirtualClient> client;
        float                          x, y, z;
        int                            dim;
        bool                           placed;
        Window                         win; // the rectangle it must send, and its margins
        // The small square views it opens (see openLoaders), a few a tick, nearest first: its own rectangle and
        // margin, or its share of a grid's (the views nearest to it).
        std::deque<ChunkBox>                          loaderTiles; // still to open
        std::vector<std::shared_ptr<ChunkViewSource>> loaders;
        bool                                          loadersPlanned = false;
        int                                           asked = 0; // view distance asked for so far (see kRadiusStep)
        void const*                                   views[2] = {nullptr, nullptr}; // its windows, as registered
    };
    std::vector<Cam> mCams;
    void             tickCams();
    // Cameras waiting to log in: one every kStartEvery ticks. Sixteen logging in at once held the server for most
    // of a second (TPS 14, 2026-11-24).
    struct PendingCam {
        std::shared_ptr<VirtualClient> client;
        float                          x, y, z;
        int                            dim;
        Window                         win;
        std::deque<ChunkBox>           loaderTiles;
        std::shared_ptr<Group>         group;
        std::string                    session;
    };
    std::deque<PendingCam> mPendingCams; // under mCamMutex
    std::atomic<int>       mPendingCount{0};
    static constexpr int   kStartEvery = 5;
    void                   startPendingCams();

public:
    // Where a camera films, to start it again after it left (restartLost).
    struct CamSpot {
        float                 x, y, z;
        Window                win;
        std::vector<ChunkBox> loaderTiles;
        int                   radius;
        Clock::time_point     restarted{};
    };
    struct Session {
        std::uint64_t            id = 0; // of this start of it: a stopped and restarted session is another one
        std::string              name, kind, title; // kind: "grid" or "cam"
        std::string              scheduled; // started by a schedule: the day (scheduledDay)
        int                      dim = 0;
        AreaBounds               area{0, 0, 0, 0, 0};
        int                      cellsX = 1, cellsZ = 1, radius = 8, part = 0; // grid: cameras across and down
        float                    x = 0, y = 150, z = 0;
        std::shared_ptr<Group>   group;
        Clock::time_point        partStarted;
        std::vector<std::string> files;      // parts that were saved, whole or cut short
        int                      failed = 0; // parts that could not be written to the end
        std::string              lastEnd;    // the last part that did not end well, and how
        Retry                    retry;      // parts that ended by themselves, one after another
        Clock::time_point        retryAt{};  // with no group: when to start again
        std::map<std::string, CamSpot> spots; // lower(camera) -> where it films (this part)
    };

private:
    std::map<std::string, Session> mSessions; // main thread only, by lower(name)
    bool                           mRestored = false;
    // rotateMinutes, maxFileMiB, maxQueueMiB: 0 = none (the default): a session is one file from start to stop.
    int                            mRotateMinutes = 0, mMaxFileMiB = 0, mMaxQueueMiB = 0, mMinFreeMiB = 2048, mMaxCameras = 16;
    // Config "squareMargin": chunks loaded around a camera's square, so that the square's border chunks are finished
    // (decorated and lit). "radiusExtra": view distance a camera asks for beyond its square's half side.
    // "innerMargin": the margin on a grid camera's sides that face another camera (-1: squareMargin).
    int                            mMargin = 6, mRadiusExtra = 1, mInnerMargin = -1;
    std::string cameraName(Session const& s, int index) const;
    void        startCameras(Session& s);
    // What became of a part's file.
    struct PartEnd {
        bool                      file = false; // there was one
        std::optional<SaveResult> result;       // none yet: still being written (see save)
    };
    PartEnd     stopCameras(Session& s, std::string const& reason);
    PartEnd     savePart(Session& s, int part, std::shared_ptr<Recording> const& rec, std::string const& reason);
    // Ends a recording without holding the server: waits for its file a few milliseconds a tick at most (nearly
    // always enough), else finishSaves calls `done` in a later tick.
    using Saved = std::function<void(Recording&, SaveResult const&)>;
    std::optional<SaveResult> save(std::shared_ptr<Recording> const& rec, std::string const& reason, Saved done);
    void                      finishSaves(bool wait = false);
    struct Saving {
        std::shared_ptr<Recording> rec;
        Saved                      done;
    };
    std::vector<Saving>    mSaving; // main thread only
    std::uint64_t          mSaveTick = ~0ull;
    Clock::time_point      mSaveUntil{};
    static constexpr auto  kSaveWait = std::chrono::milliseconds(15);
    std::uint64_t          mSessionSeq = 0;
    Clock::time_point      mWarnedQueue{};
    Meter                  mServerTicks, mOwnTicks; // from tick to tick, and Beous's own part of it
    std::uint64_t          mFreeBytes = 0;          // freeSpace(), every second while something records or is scheduled
    [[nodiscard]] std::optional<std::uint64_t> freeSpace() const;
    bool                   mRecordChat = false;     // config "recordChat"

    std::string beginSession(Session s);

    // Config "schedules" (Upkeep.cpp).
    struct ScheduleState {
        std::string       stopped;   // the day on which someone stopped it by hand: not started again for that day
        Clock::time_point retryAt{};
    };
    std::vector<Schedule>                mSchedules;
    std::map<std::string, ScheduleState> mScheduleStates;
    Clock::time_point                    mLastPlayer{}; // when a player, not a camera, was last here
    void                                 tickSchedules();

    // Config "keepDays", "maxRecordingsGiB", "autoDelete" (Upkeep.cpp).
    StorageRules      mStorageRules;
    bool              mAutoDelete = false;
    std::thread       mStorageThread;
    std::atomic<bool> mStorageRunning{false}, mStorageStop{false};
    std::size_t       mStorageReported = 0; // the storage thread's
    Clock::time_point mNextStorage{};
    void              tickStorage();
    void              stopStorage();

    bool              mCompress = false; // config "compress"
    Compressor        mCompressor;
    Clock::time_point mNextCompress{};
    bool        carryOver(Session& s);
    void        saveSessions();
    void        loadSessions();
    void        restoreSessions();
    std::vector<Session> mToRestore; // read from sessions.json at enable
    void        tickSessions();
    void        restartLost(Session& s);
    [[nodiscard]] int camerasInUse() const { return mCamCount.load() + mPendingCount.load(); }

    // How a camera gets exactly its square (Java's shape) instead of Bedrock's circle. A player has two windows: the
    // loading one (view distance + 6, GenerateTickingAndSavedOnly) and the publisher's (view distance, only chunks
    // already loaded), which is what gets sent. Both are cut by BeousSquareViewHook: the publisher's to the square,
    // the loading one to the square and mMargin around it. BDS only sends a chunk about 5 chunks inside the player's
    // own loading window (2026-11-24, a 17x17 camera: margin 2-3 sent 11x13, 4-5 sent 15x17, 6 all of it), so the
    // margin is 6. BDS still cuts the corners of a large loading window round (a circle of the box's half side + 6),
    // so a camera whose square and margin are wider than that also gets small square views (kLoaderTile wide, too
    // small to lose corners; openLoaders), which generate what was never generated. The camera asks for its
    // square's half side and mRadiusExtra only; until 2026-11-24 it asked for about 1.4 times the half side and its
    // loading window stayed a circle around the square's corners.
    [[nodiscard]] int cameraRadius(int half) const { return half + mRadiusExtra; }
    [[nodiscard]] static bool needsLoaders(Window const& w) { return w.reach() > 14; }
    static constexpr int kLoaderTile = 16;
    // Loader views opened per tick in all, and not while the server is behind (the last tick took longer than this).
    static constexpr int  kLoadersPerTick = 2;
    static constexpr int  kRadiusStep     = 8;
    static constexpr auto kSlowTick       = std::chrono::milliseconds(60);
    Clock::time_point     mLastTick{};
    Clock::duration       mTickTime{};
    void                  planLoaders(Cam& cam);
    void                  openLoaders(Player& player, Cam& cam, int& budget);

    // A new part that keeps the cameras: the next file starts with the primary camera's game start, its state, the
    // actors the recording shows and the terrain as it is now (written from the world over the next ticks).
    struct CarryJob {
        std::shared_ptr<Recording>       rec;
        std::string                      name;
        int                              dim = 0;
        std::vector<std::pair<int, int>> chunks;
        std::size_t                      next = 0;
        std::uint64_t                    written = 0, missing = 0;
        Clock::time_point                started;
        std::string                      spawn; // PlayStatus PlayerSpawn: after the chunks around the camera
        std::size_t                      spawnAfter = 0; // chunks (nearest first) written before the spawn
    };
    std::deque<CarryJob> mCarry;
    void                 noteGroupPacket(Group& g, int pid, std::string const& data, std::uint64_t cameraRid, Clock::time_point now);
    void                 runCarry();

    // /beous grid: the area cut into cellsX x cellsZ cells of equal size (they differ by one chunk at most), one camera
    // each. A camera sends its cell and one chunk around it (what stands on the border) as a rectangle. Until
    // 2026-11-24 cells were squares of one size from the area's corner: the last row and column could be a thin
    // strip filmed by a whole square camera.
    struct Cell {
        int    x0, z0, x1, z1, cx, cz; // the cell, and the camera's chunk
        Window win;
    };
    [[nodiscard]] std::vector<Cell> splitArea(AreaBounds const& a, int nx, int nz) const;
    // The cameras across and down for cells at most `side` chunks wide.
    [[nodiscard]] static std::pair<int, int> cellsFor(AreaBounds const& a, int side) {
        return {(a.cx1 - a.cx0 + side) / side, (a.cz1 - a.cz0 + side) / side};
    }
    // /beous grid without a cell size: the split that costs least, cells up to kMaxTile wide, maxCams cameras at
    // most. A camera costs what its own loading window holds and kCameraCost (a player and its connection); the
    // grid's area itself is loaded once whatever the split. {0, 0}: none fits.
    [[nodiscard]] std::pair<int, int> autoSplit(AreaBounds const& a, int maxCams) const;
    std::recursive_mutex mCamMutex; // mCams; also taken again by the send hook while a camera is being placed
    std::set<std::pair<std::uint64_t, std::uint64_t>> mCamUuids; // the cameras' player-list uuids
    std::unordered_set<std::uint64_t>  mCamRids;    // under mMutex: every virtual camera's runtime id
    std::unordered_set<std::string>    mCamNames;   // under mMutex: lower(name) of every virtual camera
    std::unordered_set<std::uint64_t>  mCamHashes;  // under mMutex: their connections
    std::unordered_map<std::string, std::shared_ptr<Group>> mGroups;     // under mMutex: by lower(name)
    std::unordered_map<std::string, std::shared_ptr<Group>> mGroupOfCam; // under mMutex: lower(camera) -> group
    std::atomic<int> mCamCount{0};

    // The cameras' chunk windows (Player::mChunkSource and its NetworkChunkPublisher's source), read by the
    // ChunkViewSource::move hook (value: the camera's window). Rebuilt from mCams whenever a
    // camera's windows change or a camera leaves, so a freed window's address never stays in it.
    mutable std::mutex                       mViewMutex;
    std::unordered_map<void const*, Window>  mSquareViews;
    void                                     registerSquareViews(Player& player, Cam& cam);
    void                                     rebuildSquareViews(); // mCamMutex held
    void                                     dropStaleQueue(Player& player, double x, double z, Window const& win);

    // What the send hook needs to hide the cameras, rebuilt when they change instead of for every packet.
    struct CamIndex {
        std::unordered_set<std::uint64_t>                                          rids;
        std::unordered_map<std::uint64_t, std::pair<std::uint64_t, std::string>> own; // connection -> rid, name
        std::vector<std::string>                                                   names;
        bool                              complete = true; // every camera's runtime id is known
    };
    std::mutex                      mIndexMutex;
    std::shared_ptr<CamIndex const> mIndex = std::make_shared<CamIndex>();
    std::shared_ptr<CamIndex const> camIndex();
    void                            rebuildCamIndex(); // mCamMutex held

public:
    // Not a camera's window: hx 0.
    [[nodiscard]] Window squareView(void const* view);
    [[nodiscard]] int  cameraCount() const { return mCamCount.load(std::memory_order_relaxed); }
    [[nodiscard]] bool hasCams() const { return mCamCount.load(std::memory_order_relaxed) > 0; }
    // A connection Beous opened for one of its cameras (not a name: anyone can join as "Cam_..." where XUIDs are
    // not checked).
    [[nodiscard]] bool isCameraConnection(std::uint64_t hash) {
        std::lock_guard lock(mMutex);
        return mCamHashes.contains(hash);
    }
    int hideCameras(std::uint64_t key, Packet const& packet, std::string const& data, std::string& replacement, bool ownRecording = false);

private:
    struct InjectQueue {
        std::deque<std::string> packets;
        Clock::time_point       queuedAt;
    };
    std::optional<std::string>              encodeChecked(FillRequest const& r);
    std::mutex                              mInjectMutex;
    std::unordered_map<void const*, InjectQueue> mInject; // peer -> raw packets to hand to BDS as received
    std::atomic<int>                        mInjectCount{0};
    std::atomic<int>                        mRequestEncoding{0};
    std::atomic<bool>                       mWarnedInject{false};
    ll::event::ListenerPtr                  mConnect, mStopping, mTick;
    std::uint64_t                           mTicks = 0;
    std::unordered_map<std::uint64_t, int>  mConnDim;      // connection -> dimension of its player (refreshed)
    std::atomic<int>                        mLiveAreas{0}; // recordings with a live area
    // Actors' unique id -> runtime id (RemoveActor carries only the unique id). Kept for a while after the actor is
    // gone: its RemoveActor can be sent after the next syncActors.
    struct KnownActor {
        std::uint64_t     rid;
        Clock::time_point seen;
    };
    std::unordered_map<std::int64_t, KnownActor> mUniqueToRuntime;
    std::map<int, std::uint64_t>            mBroadcastCounts; // packet id -> recorded from broadcasts (diagnostics)
    std::uint64_t                           mOwnSkipped = 0;  // camera copies skipped as already recorded
    int                                     mConnectionSeq = 0;

    friend struct Commands;
};

} // namespace beous
