// Outputs that fail or wait where a test wants them to.

#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

#include "recording/Recording.h"

struct Disk {
    std::atomic<int>  failWrite{-1}, failFlush{-1}; // the call that fails (0: the header's), -1: none
    std::atomic<bool> failClose{false}, blocked{false};
    std::atomic<int>  writes{0}, flushes{0};
    std::string       data; // to be read once the recording is closed
};

struct TestOutput : beous::RecordingOutput {
    std::shared_ptr<Disk> disk;
    explicit TestOutput(std::shared_ptr<Disk> d) : disk(std::move(d)) {}
    void wait() const {
        while (disk->blocked) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    bool write(std::string_view d) override {
        wait();
        if (disk->writes++ == disk->failWrite) {
            disk->data.append(d.substr(0, d.size() / 2));
            return false;
        }
        disk->data.append(d);
        return true;
    }
    bool flush() override {
        wait();
        return disk->flushes++ != disk->failFlush;
    }
    bool close() override { return !disk->failClose; }
};

inline std::shared_ptr<beous::Recording> record(std::shared_ptr<Disk> const& disk, beous::Clock::time_point origin = beous::Clock::now()) {
    return std::make_shared<beous::Recording>("none.brec", R"({"format":1})", "T", origin, std::make_unique<TestOutput>(disk));
}
