#include "reflex.h"
#include <unknwn.h>

namespace cadence::hook {
namespace {

#pragma pack(push, 8)
struct SleepStatus {  // NV_GET_SLEEP_STATUS_PARAMS_V1
    uint32_t version;
    uint8_t low_latency, fs_vrr, cpl_vsync;
    uint32_t interval_us;
    uint8_t use_game_sleep, fullscreen_iflip, fg_multiplier, dfg_control;
    uint32_t dfg_target_us;
    uint8_t reserved[114];
};
struct SleepMode {  // NV_SET_SLEEP_MODE_PARAMS_V1
    uint32_t version;
    uint8_t low_latency, boost;
    uint32_t minimum_interval_us;
    uint8_t use_markers, use_min_queue_time;
    uint8_t reserved[30];
};
#pragma pack(pop)
static_assert(sizeof(SleepStatus) == 136 && sizeof(SleepMode) == 44);

template <class T> constexpr uint32_t version1() { return static_cast<uint32_t>(sizeof(T)) | (1u << 16); }

struct Api {
    int(__cdecl* get_status)(IUnknown*, SleepStatus*) = nullptr;
    int(__cdecl* set_mode)(IUnknown*, SleepMode*) = nullptr;
    int(__cdecl* sleep)(IUnknown*) = nullptr;
    Api() {
        HMODULE m = LoadLibraryExW(sizeof(void*) == 8 ? L"nvapi64.dll" : L"nvapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) return;
        auto query = reinterpret_cast<void*(__cdecl*)(uint32_t)>(GetProcAddress(m, "nvapi_QueryInterface"));
        if (!query) return;
        auto init = reinterpret_cast<int(__cdecl*)()>(query(0x0150E828));
        if (!init || init() != 0) return;
        get_status = reinterpret_cast<int(__cdecl*)(IUnknown*, SleepStatus*)>(query(0xAEF96CA1));
        set_mode = reinterpret_cast<int(__cdecl*)(IUnknown*, SleepMode*)>(query(0xAC1CA9E0));
        sleep = reinterpret_cast<int(__cdecl*)(IUnknown*)>(query(0x852CD1D2));
    }
    bool ok() const { return get_status && set_mode && sleep; }
};
const Api& api() { static Api a; return a; }

}  // namespace

Reflex::~Reflex() { if (dev_) dev_->Release(); }

void Reflex::set_device(IUnknown* dev) {
    if (dev) dev->AddRef();
    if (dev_) dev_->Release();
    dev_ = dev;
}

bool Reflex::available() { return dev_ && api().ok() && status().ok; }

Reflex::Status Reflex::status() {
    Status r;
    if (!dev_ || !api().ok()) return r;
    SleepStatus s = {};
    s.version = version1<SleepStatus>();
    if (api().get_status(dev_, &s) != 0) return r;
    r = {true, s.low_latency != 0, s.use_game_sleep != 0, s.interval_us, s.fg_multiplier};
    return r;
}

bool Reflex::set_mode(bool low_latency, bool boost, uint32_t interval_us, bool markers) {
    if (!dev_ || !api().ok()) return false;
    SleepMode m = {};
    m.version = version1<SleepMode>();
    m.low_latency = low_latency;
    m.boost = boost;
    m.minimum_interval_us = interval_us;
    m.use_markers = markers;
    return api().set_mode(dev_, &m) == 0;
}

bool Reflex::sleep() { return dev_ && api().ok() && api().sleep(dev_) == 0; }

}  // namespace cadence::hook
