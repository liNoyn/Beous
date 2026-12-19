// config.json.

#include "mod/BeousMod.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

#include <nlohmann/json.hpp>

#include "commands/Text.h"

namespace beous {

constexpr int kMaxMiB     = 1 << 30;        // 1 PiB
constexpr int kMaxMinutes = std::chrono::duration_cast<std::chrono::minutes>(kMaxPart).count();

void BeousMod::readConfig() {
    auto file = getSelf().getModDir() / "config.json";
    nlohmann::json cfg{
        {"server",        "bds"    },
        {"dir",           "records"},
        {"rotateMinutes", 0        },
        {"maxFileMiB",    0        },
        {"maxQueueMiB",   0        },
        {"maxTotalQueueMiB", 1024  },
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
    // A wrong value costs only itself: the mod still loads, with the default for that key.
    auto& log  = getSelf().getLogger();
    auto  text = [&](char const* key, std::string fallback) {
        auto it = cfg.find(key);
        if (it == cfg.end()) return fallback;
        if (it->is_string() && !it->get_ref<std::string const&>().empty()) return it->get<std::string>();
        log.warn("config.json: \"{}\" must be a text, not {}; using \"{}\"", key, it->dump(), fallback);
        return fallback;
    };
    auto flag = [&](char const* key, bool fallback) {
        auto it = cfg.find(key);
        if (it == cfg.end()) return fallback;
        if (it->is_boolean()) return it->get<bool>();
        log.warn("config.json: \"{}\" must be true or false, not {}; using {}", key, it->dump(), fallback);
        return fallback;
    };
    auto number = [&](char const* key, int fallback, int low, int high) {
        auto it = cfg.find(key);
        if (it == cfg.end()) return fallback;
        if (!it->is_number_integer()) {
            log.warn("config.json: \"{}\" must be a whole number, not {}; using {}", key, it->dump(), fallback);
            return fallback;
        }
        // A number too large for int64 is read as unsigned.
        auto v   = it->is_number_unsigned() && it->get<std::uint64_t>() > static_cast<std::uint64_t>(high)
                     ? static_cast<std::int64_t>(high) + 1
                     : it->get<std::int64_t>();
        auto use = static_cast<int>(std::clamp<std::int64_t>(v, low, high));
        if (use != v) log.warn("config.json: \"{}\" is {}, outside {} to {}; using {}", key, it->dump(), low, high, use);
        return use;
    };
    // 0: no limit. Anything else is at least 64 MiB.
    auto limit = [&](char const* key, int fallback = 0) {
        int v = number(key, fallback, 0, kMaxMiB);
        if (v == 0 || v >= 64) return v;
        log.warn("config.json: \"{}\" is {}, less than 64; using 64", key, v);
        return 64;
    };
    mServer   = text("server", "bds");
    mFillTest = flag("fillTest", false);
    // 0 (the default): no limit. A session is then one file from start to stop, however long and large; the converter
    // needs several times the file in memory (see README.md).
    mRotateMinutes = number("rotateMinutes", 0, 0, kMaxMinutes);
    mMaxFileMiB    = limit("maxFileMiB");
    mMaxQueueMiB   = limit("maxQueueMiB");
    mMinFreeMiB    = number("minFreeMiB", 2048, 256, kMaxMiB);
    mMaxCameras    = number("maxCameras", 16, 1, 64);
    if (!flag("squareView", true)) log.warn("squareView=false was removed; cameras always load squares");
    mMargin        = number("squareMargin", 6, 0, 12);
    mRadiusExtra   = number("radiusExtra", 1, 0, 16);
    mInnerMargin   = number("innerMargin", -1, -1, 12);
    gMaxFileBytes  = static_cast<std::uint64_t>(mMaxFileMiB) << 20;
    gMaxQueueBytes = static_cast<std::uint64_t>(mMaxQueueMiB) << 20;
    // On by default, unlike the others: a disk that stops writing would otherwise take the server's memory. A
    // 129x129 camera had 8 MiB waiting at most, its whole terrain is 400 MiB (2026-12-18).
    gQueueBudget.limit = static_cast<std::uint64_t>(limit("maxTotalQueueMiB", 1024)) << 20;
    mRecover       = flag("recover", true);
    mEveryone      = flag("everyoneCanUse", false);
    if (auto language = text("language", "en"); !useLanguage(language))
        log.warn("config.json: \"language\" must be \"en\" or \"ja\", not \"{}\"; using \"en\"", language);
    mRecordChat    = flag("recordChat", false);
    mCompress      = flag("compress", false);
    mStorageRules.keepDays = number("keepDays", 0, 0, 36500);
    mStorageRules.maxBytes = static_cast<std::uint64_t>(number("maxRecordingsGiB", 0, 0, kMaxMiB >> 10)) << 30;
    mAutoDelete            = flag("autoDelete", false);
    mSchedules.clear();
    if (auto it = cfg.find("schedules"); it != cfg.end())
        mSchedules = readSchedules(*it, [&](std::string const& m) { log.warn("config.json: \"schedules\": {}", m); });
    if (mFillTest) log.warn("fillTest: filling terrain without counting the client's own replies (testing only)");
    auto dir = text("dir", "records");
    mDir     = fromUtf8(dir);
    if (mDir.is_relative()) mDir = getSelf().getModDir() / mDir;
}

} // namespace beous
