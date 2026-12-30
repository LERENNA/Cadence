// A game Cadence is loaded into (GUI side), and the auto-attach watcher.
#pragma once
#include <windows.h>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "core/profile.h"
#include "core/record.h"
#include "core/telemetry.h"
#include "win/inject.h"

namespace cadence::app {

class Session {
public:
    Session(win::InjectResult&& r, std::wstring exe);
    DWORD pid() const { return pid_; }
    const std::wstring& exe() const { return exe_; }
    bool alive() const;
    proto::Shared& shared() { return block_->get(); }
    double qpc_freq() const { return freq_; }

    // Pulls new frame records from the game (call once per UI frame).
    void poll();
    void reset_stats() { recent_.clear(); }
    const std::deque<proto::FrameRecord>& recent() const { return recent_; }
    int64_t lost() const { return reader_.lost(); }

    void start_recording() { rec_.clear(); recording_ = true; }
    std::vector<proto::FrameRecord> stop_recording() { recording_ = false; return std::move(rec_); }
    bool recording() const { return recording_; }
    size_t recorded() const { return rec_.size(); }

private:
    DWORD pid_;
    std::wstring exe_;
    std::unique_ptr<win::SharedBlock> block_;
    win::UniqueHandle process_;
    RingReader reader_;
    std::deque<proto::FrameRecord> recent_;
    std::vector<proto::FrameRecord> rec_, scratch_;
    bool recording_ = false;
    double freq_;
    static constexpr size_t kRecentMax = 60000;
    static constexpr size_t kRecordMax = 2'000'000;  // ~2.3 h at 240 fps, ~150 MB cap
};

struct WatchEvent {
    std::wstring exe;
    DWORD pid = 0;
    bool attached = false;
    std::wstring message;
    win::InjectResult result;
};

// Auto-attach: polls the process list once per second (event-driven process-start detection
// needs WMI or admin-only ETW) and attaches to processes matching auto-attach profiles once
// they are 3 s old. Each pid is tried once.
class Watcher {
public:
    explicit Watcher(HWND notify, UINT msg) : notify_(notify), msg_(msg) {}
    ~Watcher() { stop(); }
    void start();
    void stop();
    void set_profiles(const ProfileSet& p);
    void forget(DWORD pid);
    std::vector<WatchEvent> take_events();

private:
    void run();
    HWND notify_;
    UINT msg_;
    std::mutex mu_;
    ProfileSet profiles_;
    std::vector<DWORD> tried_;
    std::vector<WatchEvent> events_;
    HANDLE thread_ = nullptr;
    win::UniqueHandle stop_ev_;
};

}  // namespace cadence::app
