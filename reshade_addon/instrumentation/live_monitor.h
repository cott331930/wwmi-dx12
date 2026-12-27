#pragma once
// live_monitor.h -- All-in-one live anomaly monitor (overlay A30, snapshot A31, corner OSD).
// Compiled in both Release and Debug so users can toggle one switch to arm all anomaly watches,
// see per-component stability + live A/B isolation in-game, and save a compact snapshot report.
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace reshade::api {
struct effect_runtime;
}

enum class MonitorEventKind : uint8_t {
    CompFlap = 0,
    StencilFlap,
    SkOrder,
    SkWait,
    RelocDecline,
    TexFlip,
    TexFlicker,
    TexNoSwap,
    ShadowMiss,
    Count,
};

struct MonitorEvent {
    uint32_t frame = 0;
    MonitorEventKind kind = MonitorEventKind::CompFlap;
    int mod_id = -1;
    int comp_idx = -1;
    char stamp[16] = {};
    char detail[192] = {};
};

struct MonitorCompFrame {
    uint16_t base_draws = 0; // rtv >= 2, !shadow
    uint16_t vel_draws = 0; // rtv == 1, !shadow
    uint16_t shadow_draws = 0; // shadow or rtv == 0
    uint16_t replaced_draws = 0;
    uint8_t stencil_count = 0;
    uint16_t stencil_vals[6] = {};
    uint8_t pso_count = 0;
    uint64_t pso_vals[8] = {};
    uint64_t stencil_sig = 0;
    uint32_t total_flaps = 0;
    uint32_t stable_frames = 0;
    uint32_t last_flap_frame = 0;
};

struct MonitorSnapshotView {
    bool active = false;
    bool show_osd = true;
    bool framegen_on = false;
    uint32_t frame_id = 0;
    uint64_t counts[(size_t)MonitorEventKind::Count] = {};
    uint64_t total_anomalies = 0;
    std::unordered_map<uint64_t, MonitorCompFrame> comps;
    std::vector<MonitorEvent> events; // newest first
    std::string last_snapshot_path;
};

class LiveMonitor {
public:
    static const char* KindName(MonitorEventKind k);
    static uint64_t CompKey(int mod_id, int comp_idx)
    {
        return ((uint64_t)(uint32_t)mod_id << 32) | (uint32_t)comp_idx;
    }

    bool Active() const { return active_.load(std::memory_order_relaxed); }
    bool ShowOsd() const { return show_osd_.load(std::memory_order_relaxed); }

    void SetActive(bool on);
    void SetShowOsd(bool show);
    void Shutdown();
    void Reset();

    void NoteComponentDraw(int mod_id, int comp_idx, uint32_t rtv_count, bool is_shadow, uint32_t stencil_ref,
        uint64_t pso_hash, bool replaced);
    void NoteEvent(MonitorEventKind kind, int mod_id, int comp_idx, const char* fmt, ...);

    // Called once per frame on the present thread.
    void EndFrame(uint32_t frame_id, bool focused);

    std::string SaveSnapshot(const char* trigger);
    MonitorSnapshotView CopyView() const;
    void DrawOsd();

private:
    static constexpr size_t kRingSize = 64;

    void RefreshWatches();
    void DisarmWatches();
    void SyncOsdRegistration();
    void PushEventLocked(MonitorEventKind kind, int mod_id, int comp_idx, uint32_t frame, const char* detail);
    static uint64_t ComputeStencilSig(const MonitorCompFrame& c);
    static std::string FormatStencils(const MonitorCompFrame& c);

    std::atomic<bool> active_{ false };
    std::atomic<bool> show_osd_{ true };
    bool osd_registered_ = false;
    bool prev_hotkey_ = false;

    mutable std::mutex mtx_;
    uint32_t last_frame_id_ = 0;
    uint64_t prev_pq_same_ = 0;
    uint64_t prev_pq_diff_ = 0;
    bool framegen_on_ = false;
    uint64_t counts_[(size_t)MonitorEventKind::Count] = {};

    std::unordered_map<uint64_t, MonitorCompFrame> cur_comps_;
    std::unordered_map<uint64_t, MonitorCompFrame> prev_comps_;
    std::unordered_map<uint64_t, uint32_t> comp_flaps_;
    std::unordered_map<uint64_t, uint32_t> comp_stable_;
    std::unordered_map<uint64_t, uint32_t> comp_last_flap_;

    MonitorEvent ring_[kRingSize] = {};
    size_t ring_head_ = 0;
    size_t ring_count_ = 0;

    std::string last_snapshot_path_;
    uint64_t snapshot_toast_until_ms_ = 0;
};

extern LiveMonitor g_live_monitor;

void DrawMonitorOsd(reshade::api::effect_runtime* runtime);
