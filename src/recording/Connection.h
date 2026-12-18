#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "mod/Common.h"
#include "recording/Recording.h"
#include "recording/TerrainFill.h"

namespace beous {

// ------------------------------------------------------------------ connections and armed names

struct Pending {
    Clock::time_point                                     first;
    std::vector<std::pair<Clock::time_point, std::string>> packets;
    std::size_t                                           bytes = 0;
};

// The live area of /beous area (chunk bounds, inclusive): block changes and players in it go into the recording.
struct AreaBounds {
    int dimId, cx0, cz0, cx1, cz1;
    [[nodiscard]] bool containsChunk(int dim, int cx, int cz) const {
        return dim == dimId && cx >= cx0 && cx <= cx1 && cz >= cz0 && cz <= cz1;
    }
    [[nodiscard]] bool containsBlock(int dim, int x, int z) const { return containsChunk(dim, x >> 4, z >> 4); }
};

struct Group {
    std::string                                                               name;
    std::shared_ptr<Recording>                                                rec;
    std::uint64_t                                                             primary = 0;
    std::unordered_map<std::uint64_t, std::unordered_set<std::uint64_t>>      present; // actor rid -> cameras that have it
    std::unordered_map<std::uint64_t, std::uint64_t>                          chunkOwner; // chunk -> camera that recorded it
    std::unordered_map<std::size_t, Clock::time_point>                        seen;
    std::vector<std::string>                                                  cams;
    std::optional<AreaBounds>                                                 area; // the grid's area
    std::string                                                               title;
    int                                                                       part = 1;
    int                                                                       joined = 0; // cameras that joined (under mMutex)
    bool                                                                      startFailed = false; // no file (under mMutex)
    bool                                                                      lost = false; // split: a camera cannot come back (under mMutex)
    // Further cameras that left, to be started again into this same recording (under mMutex): their names, and the
    // connection each left from (what it had in the recording is handed to the camera that comes back).
    std::vector<std::string>                                                  rejoin;
    std::unordered_map<std::string, std::uint64_t>                            lostKey; // lower(camera) -> connection
    bool                                                                      warnedMissing = false;
    bool                                                                      coverageChecked = false;
    // For the live converter (header "archiveRadius"): the farthest chunk any camera can receive from any chunk
    // publisher centre, as a converter measures it. -1: unknown.
    int                                                                       archiveRadius = -1;
    // Carrying a session over to its next part without the cameras logging in again (BeousMod::carryOver): what the
    // primary camera received up to its spawn, the last packet of each kind that sets the player's state, and the
    // player list. Under mMutex.
    std::vector<std::pair<Clock::time_point, std::string>>                    startPackets;
    std::size_t                                                               startBytes = 0;
    bool                                                                      startDone  = false;
    std::map<int, std::string>                                                lastState;
    std::vector<std::string>                                                  playerList;
    std::uint64_t                                                             limitBytes = 0; // 0: config maxFileMiB
};

struct Conn {
    std::shared_ptr<Group>     group;     // /beous grid: the shared recording this camera feeds
    std::optional<AreaBounds>  area;
    std::unordered_map<std::size_t, Clock::time_point> seen; // area packets already in this recording (dedupe)
    std::unordered_set<std::uint64_t> bdsShown; // runtime ids of players BDS itself added for this connection
    struct Tracked {
        std::int64_t uid;
    };
    std::unordered_map<std::uint64_t, Tracked> ours; // actors this recording added itself (live area)
    std::unordered_set<std::uint64_t> areaActors;    // actors in the area now (refreshed by syncActors)
    std::unordered_set<std::uint64_t> unshowable;    // actors without an add packet (never shown to clients)
    std::uint64_t                     cameraRid = 0; // the recorded player itself
    std::unique_ptr<Pending>   pending;   // before the player is known
    std::shared_ptr<Recording> recording; // the armed player's connection
    std::string                player;    // known once recording
    TerrainFill                fill;      // from the first packet on (chunks arrive before the player is known)
};

std::uint64_t groupChunkKey(int dim, int x, int z);

} // namespace beous
