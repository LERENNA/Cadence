#include "session.h"
#include <algorithm>
#include "win/process.h"

namespace cadence::app {

Session::Session(win::InjectResult&& r, std::wstring exe)
    : pid_(r.pid), exe_(std::move(exe)), block_(std::move(r.block)), process_(std::move(r.process)) {
    freq_ = static_cast<double>(block_->get().qpc_freq);
    if (freq_ <= 0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        freq_ = static_cast<double>(f.QuadPart);
    }
    reader_.sync_to_end(block_->get());
}

bool Session::alive() const {
    if (process_) return WaitForSingleObject(process_.get(), 0) == WAIT_TIMEOUT;
    return win::process_alive(pid_);
}

void Session::poll() {
    scratch_.clear();
    reader_.read(block_->get(), scratch_);
    for (auto& r : scratch_) recent_.push_back(r);
    while (recent_.size() > kRecentMax) recent_.pop_front();
    if (recording_) {
        size_t room = kRecordMax > rec_.size() ? kRecordMax - rec_.size() : 0;
        rec_.insert(rec_.end(), scratch_.begin(), scratch_.begin() + static_cast<ptrdiff_t>(std::min(room, scratch_.size())));
    }
}

// ---------------------------------------------------------------- watcher
void Watcher::start() {
    if (thread_) return;
    stop_ev_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    thread_ = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD { static_cast<Watcher*>(p)->run(); return 0; }, this, 0, nullptr);
}

void Watcher::stop() {
    if (!thread_) return;
    SetEvent(stop_ev_.get());
    WaitForSingleObject(thread_, 5000);
    CloseHandle(thread_);
    thread_ = nullptr;
}

void Watcher::set_profiles(const ProfileSet& p) {
    std::lock_guard lk(mu_);
    profiles_ = p;
}

void Watcher::forget(DWORD pid) {
    std::lock_guard lk(mu_);
    std::erase(tried_, pid);
}

std::vector<WatchEvent> Watcher::take_events() {
    std::lock_guard lk(mu_);
    return std::move(events_);
}

static double process_age_s(DWORD pid) {
    win::UniqueHandle h(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    FILETIME c, e, k, u;
    if (!h || !GetProcessTimes(h.get(), &c, &e, &k, &u)) return -1;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER a{{c.dwLowDateTime, c.dwHighDateTime}}, b{{now.dwLowDateTime, now.dwHighDateTime}};
    return static_cast<double>(b.QuadPart - a.QuadPart) / 1e7;
}

void Watcher::run() {
    SetThreadDescription(GetCurrentThread(), L"Cadence auto-attach");
    while (WaitForSingleObject(stop_ev_.get(), 1000) == WAIT_TIMEOUT) {
        ProfileSet profiles;
        {
            std::lock_guard lk(mu_);
            profiles = profiles_;
        }
        bool any = std::any_of(profiles.profiles.begin(), profiles.profiles.end(), [](auto& p) { return p.auto_attach; });
        if (!any) continue;
        auto procs = win::list_processes();
        // Forget pids that exited so a relaunch with a recycled pid is handled.
        {
            std::lock_guard lk(mu_);
            std::erase_if(tried_, [&](DWORD pid) {
                return std::none_of(procs.begin(), procs.end(), [&](auto& p) { return p.pid == pid; });
            });
        }
        for (auto& pe : procs) {
            const Profile* prof = profiles.find(win::to_utf8(pe.exe));
            if (!prof || !prof->auto_attach) continue;
            {
                std::lock_guard lk(mu_);
                if (std::find(tried_.begin(), tried_.end(), pe.pid) != tried_.end()) continue;
            }
            if (win::SharedBlock::open(pe.pid)) {  // already loaded (e.g. by cadencectl)
                std::lock_guard lk(mu_);
                tried_.push_back(pe.pid);
                continue;
            }
            double age = process_age_s(pe.pid);
            if (age >= 0 && age < 3.0) continue;  // let the game initialise first
            WatchEvent ev;
            ev.exe = pe.exe;
            ev.pid = pe.pid;
            ev.result = win::attach(pe.pid, *prof);
            ev.attached = ev.result.ok;
            ev.message = ev.result.ok ? (L"Attached to " + pe.exe + (ev.result.error.empty() ? L"" : L" - " + ev.result.error))
                                      : (pe.exe + L": " + ev.result.error);
            std::lock_guard lk(mu_);
            tried_.push_back(pe.pid);
            events_.push_back(std::move(ev));
            PostMessageW(notify_, msg_, 0, 0);
        }
    }
}

}  // namespace cadence::app
