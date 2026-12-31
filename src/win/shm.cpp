#include "shm.h"
#include <sddl.h>
#include <new>

namespace cadence::win {

std::wstring mapping_name(DWORD pid) { return L"Local\\Cadence.v2." + std::to_wstring(pid); }

namespace {
// The account a process runs as, as text ("S-1-5-..."), empty if unknown.
std::wstring account_of(HANDLE process) {
    HANDLE t = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &t)) return {};
    UniqueHandle token(t);
    alignas(TOKEN_USER) BYTE buf[256];
    DWORD n = 0;
    LPWSTR s = nullptr;
    if (!GetTokenInformation(token.get(), TokenUser, buf, sizeof buf, &n) || !ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buf)->User.Sid, &s)) return {};
    std::wstring r = s;
    LocalFree(s);
    return r;
}

// By default an administrator's objects are closed to normal programs of the same user, so a game could not open a
// block that an elevated Cadence made. This grants the user of both sides by name.
struct BlockAccess {
    SECURITY_ATTRIBUTES sa = {sizeof(SECURITY_ATTRIBUTES)};
    explicit BlockAccess(DWORD pid) {
        if (pid == GetCurrentProcessId()) return;  // the DLL inside its game: the block normally exists, and it is loading
        std::wstring acl = L"D:(A;;GA;;;SY)(A;;GA;;;BA)";
        const std::wstring me = account_of(GetCurrentProcess());
        if (me.empty()) return;
        acl += L"(A;;GA;;;" + me + L")";
        UniqueHandle h(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
        const std::wstring other = h ? account_of(h.get()) : L"";
        if (!other.empty() && other != me) acl += L"(A;;GA;;;" + other + L")";
        ConvertStringSecurityDescriptorToSecurityDescriptorW(acl.c_str(), SDDL_REVISION_1, &sa.lpSecurityDescriptor, nullptr);
    }
    ~BlockAccess() { if (sa.lpSecurityDescriptor) LocalFree(sa.lpSecurityDescriptor); }
    SECURITY_ATTRIBUTES* get() { return sa.lpSecurityDescriptor ? &sa : nullptr; }
};
}  // namespace

std::unique_ptr<SharedBlock> SharedBlock::create(DWORD pid) {
    std::unique_ptr<SharedBlock> b(new SharedBlock());
    b->pid_ = pid;
    const DWORD size = static_cast<DWORD>(sizeof(proto::Shared));
    BlockAccess access(pid);
    SetLastError(0);
    b->map_.reset(CreateFileMappingW(INVALID_HANDLE_VALUE, access.get(), PAGE_READWRITE, 0, size, mapping_name(pid).c_str()));
    if (!b->map_) return nullptr;
    const bool existed = GetLastError() == ERROR_ALREADY_EXISTS;
    b->view_ = UniqueView(MapViewOfFile(b->map_.get(), FILE_MAP_ALL_ACCESS, 0, 0, size));
    if (!b->view_.get()) return nullptr;
    b->shared_ = static_cast<proto::Shared*>(b->view_.get());
    if (!existed || b->shared_->magic != proto::kMagic || b->shared_->version != proto::kVersion) {
        // Pagefile-backed mappings start zeroed; atomics are valid at zero.
        proto::make_default(*b->shared_);
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        b->shared_->qpc_freq = f.QuadPart;
        b->fresh_ = true;
    }
    return b;
}

std::unique_ptr<SharedBlock> SharedBlock::open(DWORD pid) {
    std::unique_ptr<SharedBlock> b(new SharedBlock());
    b->pid_ = pid;
    b->map_.reset(OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, mapping_name(pid).c_str()));
    if (!b->map_) return nullptr;
    b->view_ = UniqueView(MapViewOfFile(b->map_.get(), FILE_MAP_ALL_ACCESS, 0, 0, sizeof(proto::Shared)));
    if (!b->view_.get()) return nullptr;
    b->shared_ = static_cast<proto::Shared*>(b->view_.get());
    if (b->shared_->magic != proto::kMagic || b->shared_->version != proto::kVersion ||
        b->shared_->struct_size != sizeof(proto::Shared))
        return nullptr;
    return b;
}

proto::Config to_wire(const Profile& p) {
    proto::Config c{};
    c.mode = static_cast<int32_t>(p.pacer.mode);
    c.placement = static_cast<int32_t>(p.pacer.placement);
    c.wait_method = static_cast<int32_t>(p.wait.method);
    c.headroom = static_cast<int32_t>(p.headroom);
    c.flags = (p.pacer.auto_offset ? proto::kCfgAutoOffset : 0) | (p.wait.boost_priority ? proto::kCfgBoostPriority : 0) |
              (p.frame_stats ? 0 : proto::kCfgNoFrameStats) | (p.power_optout ? 0 : proto::kCfgNoPowerOptOut) |
              (p.steady ? proto::kCfgSteady : 0) | (p.reflex_boost ? proto::kCfgReflexBoost : 0) | ((p.fg_multiplier & 15) << proto::kCfgFgShift);
    c.max_frame_latency = p.max_frame_latency;
    c.fps = p.pacer.fps;
    c.headroom_fps = p.headroom_fps;
    c.guard_us = p.pacer.guard_us;
    c.predictor_decay_us = p.pacer.predictor_decay_us;
    c.sync_offset_us = p.pacer.sync_offset_us;
    c.min_confidence = p.pacer.min_confidence;
    c.min_spin_us = p.wait.min_spin_us;
    c.max_spin_us = p.wait.max_spin_us;
    return c;
}

Profile from_wire(const proto::Config& c) {
    Profile p;
    p.pacer.mode = static_cast<Mode>(c.mode);
    p.pacer.placement = static_cast<Placement>(c.placement);
    p.wait.method = static_cast<WaitMethod>(c.wait_method);
    p.headroom = static_cast<Headroom>(c.headroom);
    p.pacer.auto_offset = (c.flags & proto::kCfgAutoOffset) != 0;
    p.wait.boost_priority = (c.flags & proto::kCfgBoostPriority) != 0;
    p.frame_stats = (c.flags & proto::kCfgNoFrameStats) == 0;
    p.power_optout = (c.flags & proto::kCfgNoPowerOptOut) == 0;
    p.steady = (c.flags & proto::kCfgSteady) != 0;
    p.reflex_boost = (c.flags & proto::kCfgReflexBoost) != 0;
    p.fg_multiplier = (c.flags >> proto::kCfgFgShift) & 15;
    p.max_frame_latency = c.max_frame_latency;
    p.pacer.fps = c.fps;
    p.headroom_fps = c.headroom_fps;
    p.pacer.guard_us = c.guard_us;
    p.pacer.predictor_decay_us = c.predictor_decay_us;
    p.pacer.sync_offset_us = c.sync_offset_us;
    p.pacer.min_confidence = c.min_confidence;
    p.wait.min_spin_us = c.min_spin_us;
    p.wait.max_spin_us = c.max_spin_us;
    sanitize(p);
    return p;
}

void publish_config(proto::Shared& s, const proto::Config& c) {
    // Seqlock: odd while writing, so the DLL never applies a half-written config.
    s.config_seq.fetch_add(1, std::memory_order_acq_rel);
    std::atomic_thread_fence(std::memory_order_release);
    s.config = c;
    s.config_seq.fetch_add(1, std::memory_order_release);
}

}  // namespace cadence::win
