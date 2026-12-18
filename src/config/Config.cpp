// config.json.

#include "mod/BeousMod.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>

#include <nlohmann/json.hpp>

namespace beous {

void BeousMod::readConfig() {
    auto file = getSelf().getModDir() / "config.json";
    nlohmann::json cfg{
        {"server",        "bds"    },
        {"dir",           "records"},
        {"rotateMinutes", 0        },
        {"maxFileMiB",    0        },
        {"maxQueueMiB",   0        },
        {"minFreeMiB",    2048     },
        {"maxCameras",    16       }
    };
    try {
        if (std::filesystem::exists(file)) {
            std::ifstream in(file);
            cfg.update(nlohmann::json::parse(in));
        } else {
            std::ofstream(file) << cfg.dump(2);
        }
    } catch (std::exception const& e) {
        getSelf().getLogger().error("Cannot read config.json (using defaults): {}", e.what());
    }
    mServer   = cfg.value("server", "bds");
    mFillTest      = cfg.value("fillTest", false);
    // 0 (the default): no limit. A session is then one file from start to stop, however long and large; the converter
    // needs several times the file in memory (see README.md).
    mRotateMinutes = std::max(0, cfg.value("rotateMinutes", 0));
    mMaxFileMiB    = cfg.value("maxFileMiB", 0) <= 0 ? 0 : std::max(64, cfg.value("maxFileMiB", 0));
    mMaxQueueMiB   = cfg.value("maxQueueMiB", 0) <= 0 ? 0 : std::max(64, cfg.value("maxQueueMiB", 0));
    mMinFreeMiB    = std::max(256, cfg.value("minFreeMiB", 2048));
    mMaxCameras    = std::clamp(cfg.value("maxCameras", 16), 1, 64);
    if (!cfg.value("squareView", true))
        getSelf().getLogger().warn("squareView=false was removed; cameras always load squares");
    mMargin        = std::clamp(cfg.value("squareMargin", 6), 0, 12);
    mRadiusExtra   = std::clamp(cfg.value("radiusExtra", 1), 0, 16);
    mInnerMargin   = std::clamp(cfg.value("innerMargin", -1), -1, 12);
    gMaxFileBytes  = static_cast<std::uint64_t>(mMaxFileMiB) << 20;
    gMaxQueueBytes = static_cast<std::uint64_t>(mMaxQueueMiB) << 20;
    mEveryone     = cfg.value("everyoneCanUse", false);
    if (mFillTest) getSelf().getLogger().warn("fillTest: filling terrain without counting the client's own replies (testing only)");
    mDir    = std::filesystem::path(std::u8string_view(
        reinterpret_cast<char8_t const*>(cfg.value("dir", "records").c_str())
    ));
    if (mDir.is_relative()) mDir = getSelf().getModDir() / mDir;
}

} // namespace beous
