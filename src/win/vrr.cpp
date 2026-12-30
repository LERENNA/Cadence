#include "vrr.h"
#include <mutex>
#include "handle.h"

namespace cadence::win {
namespace {

// NV_GET_VRR_INFO_V1 (nvapi.h). Behaviour checked on an RTX 4090 with a G-SYNC Compatible TV:
// possible + in_mode are set while G-SYNC is switched on; enabled + requested only while a
// game's frames drive the refresh.
struct NvVrrInfo {
    unsigned version;
    unsigned enabled : 1, possible : 1, requested : 1, indicator : 1, in_mode : 1, reserved : 27;
    unsigned reserved_ex[4];
};
static_assert(sizeof(NvVrrInfo) == 24);

struct NvApi {
    int(__cdecl* display_id)(const char*, unsigned*) = nullptr;
    int(__cdecl* vrr_info)(unsigned, NvVrrInfo*) = nullptr;
    NvApi() {
        HMODULE m = LoadLibraryExW(sizeof(void*) == 8 ? L"nvapi64.dll" : L"nvapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) return;
        auto query = reinterpret_cast<void*(__cdecl*)(unsigned)>(GetProcAddress(m, "nvapi_QueryInterface"));
        if (!query) return;
        auto init = reinterpret_cast<int(__cdecl*)()>(query(0x0150E828));
        if (!init || init() != 0) return;
        display_id = reinterpret_cast<int(__cdecl*)(const char*, unsigned*)>(query(0xAE457190));
        vrr_info = reinterpret_cast<int(__cdecl*)(unsigned, NvVrrInfo*)>(query(0xDF8FDA57));
    }
};

}  // namespace

VrrState driver_vrr_state(const std::wstring& gdi_name) {
    static NvApi api;
    if (!api.display_id || !api.vrr_info) return VrrState::Unknown;
    unsigned id = 0;
    if (api.display_id(to_utf8(gdi_name).c_str(), &id) != 0) return VrrState::Unknown;  // other GPU
    NvVrrInfo v = {};
    v.version = static_cast<unsigned>(sizeof v) | (1u << 16);
    if (api.vrr_info(id, &v) != 0) return VrrState::Unknown;
    if (v.enabled) return VrrState::Active;
    return v.possible && v.in_mode ? VrrState::Ready : VrrState::Off;
}

// ---------------------------------------------------------------- monitor thread
struct VrrMonitor::State {
    UniqueHandle wake{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    std::mutex mu;  // guards everything below
    bool stop = false;
    std::wstring display;
    DWORD pid = 0;
    int unused_s = 0;  // seconds in a row the game was in front without VRR
    VrrReading r;
};

VrrMonitor::VrrMonitor() : st_(std::make_shared<State>()) {
    auto* ref = new std::shared_ptr<State>(st_);  // the thread keeps the state alive
    thread_ = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
        std::unique_ptr<std::shared_ptr<State>> holder(static_cast<std::shared_ptr<State>*>(p));
        State& s = **holder;
        SetThreadDescription(GetCurrentThread(), L"Cadence VRR monitor");
        for (;;) {
            std::wstring display;
            DWORD pid;
            {
                std::lock_guard lk(s.mu);
                if (s.stop) return 0;
                display = s.display;
                pid = s.pid;
            }
            if (!display.empty()) {
                const VrrState v = driver_vrr_state(display);
                DWORD front = 0;
                GetWindowThreadProcessId(GetForegroundWindow(), &front);
                std::lock_guard lk(s.mu);
                if (display == s.display && pid == s.pid) {
                    s.r.now = v;
                    if (pid && front == pid && v != VrrState::Unknown) {
                        s.unused_s = v == VrrState::Active ? 0 : s.unused_s + 1;
                        if (v == VrrState::Active) s.r.in_game = VrrState::Active;
                        else if (s.unused_s >= 4) s.r.in_game = v;  // not just the switch back into the game
                    }
                }
            }
            WaitForSingleObject(s.wake.get(), pid ? 1000 : 3000);
        }
    }, ref, 0, nullptr);
    if (!thread_) delete ref;
}

VrrMonitor::~VrrMonitor() {
    {
        std::lock_guard lk(st_->mu);
        st_->stop = true;
    }
    SetEvent(st_->wake.get());
    if (thread_) {
        WaitForSingleObject(thread_, 500);
        CloseHandle(thread_);
    }
}

void VrrMonitor::watch(const std::wstring& gdi_name, DWORD game_pid) {
    std::lock_guard lk(st_->mu);
    if (st_->display == gdi_name && st_->pid == game_pid) return;
    if (st_->display != gdi_name) st_->r.now = VrrState::Unknown;
    st_->display = gdi_name;
    st_->pid = game_pid;
    st_->unused_s = 0;
    st_->r.in_game = VrrState::Unknown;
    SetEvent(st_->wake.get());
}

VrrReading VrrMonitor::reading() const {
    std::lock_guard lk(st_->mu);
    return st_->r;
}

}  // namespace cadence::win
