// live_monitor.cpp -- All-in-one live anomaly monitor implementation.
#include "live_monitor.h"
#include "diag_arms.h"
#include "../addon/addon.h"
#include "../addon/settings.h"
#include "../build_stamp.h"
#include "../core/frame_clock.h"
#include "../core/log.h"
#include "../core/utils.h"
#include "../draw/draw_toggles.h"
#include "../mods/component_table.h"
#include "../mods/mod_registry.h"
#include "../mods/mod_set.h"
#include "../present/present_toggles.h"
#include "../shapekeys/sk_toggles.h"
#include "../textures/tex_select.h"
#include "../textures/tex_toggles.h"
#include <imgui.h>
#include <reshade.hpp>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

LiveMonitor g_live_monitor;

void DrawMonitorOsd(reshade::api::effect_runtime*)
{
    g_live_monitor.DrawOsd();
}

const char* LiveMonitor::KindName(MonitorEventKind k)
{
    switch (k) {
    case MonitorEventKind::CompFlap: return "COMP-FLAP";
    case MonitorEventKind::StencilFlap: return "STENCIL-FLAP";
    case MonitorEventKind::SkOrder: return "SK-ORDER";
    case MonitorEventKind::SkWait: return "SK-WAIT";
    case MonitorEventKind::RelocDecline: return "RELOC-DECL";
    case MonitorEventKind::TexFlip: return "TEXFLIP";
    case MonitorEventKind::TexFlicker: return "TEXFLICKER";
    case MonitorEventKind::TexNoSwap: return "TEXNOSWAP";
    case MonitorEventKind::ShadowMiss: return "SHADOW-MISS";
    default: return "EVENT";
    }
}

uint64_t LiveMonitor::ComputeStencilSig(const MonitorCompFrame& c)
{
    if (c.stencil_count == 0) return 0;
    uint16_t sorted[6] = {};
    for (uint8_t i = 0; i < c.stencil_count; ++i) sorted[i] = c.stencil_vals[i];
    std::sort(sorted, sorted + c.stencil_count);
    uint64_t sig = 14695981039346656037ull;
    for (uint8_t i = 0; i < c.stencil_count; ++i) {
        sig ^= sorted[i];
        sig *= 1099511628211ull;
    }
    return sig;
}

std::string LiveMonitor::FormatStencils(const MonitorCompFrame& c)
{
    if (c.stencil_count == 0) return "-";
    uint16_t sorted[6] = {};
    for (uint8_t i = 0; i < c.stencil_count; ++i) sorted[i] = c.stencil_vals[i];
    std::sort(sorted, sorted + c.stencil_count);
    std::string out;
    char buf[16];
    for (uint8_t i = 0; i < c.stencil_count; ++i) {
        sprintf_s(buf, "%s%u", i ? "," : "", (unsigned)sorted[i]);
        out += buf;
    }
    return out;
}

void LiveMonitor::SyncOsdRegistration()
{
    const bool want = active_.load(std::memory_order_relaxed) && show_osd_.load(std::memory_order_relaxed);
    if (want && !osd_registered_) {
        reshade::register_overlay("OSD", DrawMonitorOsd);
        osd_registered_ = true;
    } else if (!want && osd_registered_) {
        reshade::unregister_overlay("OSD", DrawMonitorOsd);
        osd_registered_ = false;
    }
}

void LiveMonitor::RefreshWatches()
{
    if (g_diag_arms.texflip_arm.load(std::memory_order_relaxed) < 60)
        g_diag_arms.texflip_arm.store(120, std::memory_order_relaxed);
    if (g_diag_arms.texnoswap_arm.load(std::memory_order_relaxed) < 60)
        g_diag_arms.texnoswap_arm.store(120, std::memory_order_relaxed);
    if (g_diag_arms.shadow_recog_watch.load(std::memory_order_relaxed) < 60)
        g_diag_arms.shadow_recog_watch.store(240, std::memory_order_relaxed);
    g_tex_select.ArmFlickerWatch(120);
}

void LiveMonitor::DisarmWatches()
{
    if (g_addon.capture_mode) return;
    g_diag_arms.texflip_arm.store(0, std::memory_order_relaxed);
    g_diag_arms.texnoswap_arm.store(0, std::memory_order_relaxed);
    g_diag_arms.shadow_recog_watch.store(0, std::memory_order_relaxed);
    g_tex_select.ArmFlickerWatch(0);
}

void LiveMonitor::SetActive(bool on)
{
    const bool was = active_.exchange(on, std::memory_order_relaxed);
    if (was == on) {
        SyncOsdRegistration();
        return;
    }
    if (on) {
        {
            std::lock_guard l(mtx_);
            cur_comps_.clear();
            prev_comps_.clear();
            comp_stable_.clear();
            prev_pq_same_ = g_present_stats.presentq_same.load(std::memory_order_relaxed);
            prev_pq_diff_ = g_present_stats.presentq_diff.load(std::memory_order_relaxed);
            prev_hotkey_ = false;
        }
        ++g_diag_arms.texflip_gen;
        g_diag_arms.texnoswap_n.store(0, std::memory_order_relaxed);
        ++g_diag_arms.texnoswap_gen;
        RefreshWatches();
        SyncOsdRegistration();
        logger::write("MONITOR: ON (A30) -- all watches armed (CompFlap, StencilFlap, SkOrder, SkWait, RelocDecline, "
                      "TexFlip, TexFlicker, TexNoSwap, ShadowMiss); Numpad * = save snapshot");
    } else {
        DisarmWatches();
        SyncOsdRegistration();
        {
            std::lock_guard l(mtx_);
            cur_comps_.clear();
            prev_comps_.clear();
            comp_stable_.clear();
        }
        logger::write("MONITOR: OFF (A30)");
    }
}

void LiveMonitor::SetShowOsd(bool show)
{
    show_osd_.store(show, std::memory_order_relaxed);
    SyncOsdRegistration();
}

void LiveMonitor::Shutdown()
{
    active_.store(false, std::memory_order_relaxed);
    SyncOsdRegistration();
}

void LiveMonitor::Reset()
{
    std::lock_guard l(mtx_);
    std::memset(counts_, 0, sizeof(counts_));
    comp_flaps_.clear();
    comp_last_flap_.clear();
    comp_stable_.clear();
    ring_head_ = 0;
    ring_count_ = 0;
    if (active_.load(std::memory_order_relaxed)) {
        ++g_diag_arms.texflip_gen;
        g_diag_arms.texnoswap_n.store(0, std::memory_order_relaxed);
        ++g_diag_arms.texnoswap_gen;
    }
}

void LiveMonitor::NoteComponentDraw(int mod_id, int comp_idx, uint32_t rtv_count, bool is_shadow, uint32_t stencil_ref,
    uint64_t pso_hash, bool replaced)
{
    if (!active_.load(std::memory_order_relaxed) || mod_id < 0 || comp_idx < 0) return;
    std::lock_guard l(mtx_);
    MonitorCompFrame& c = cur_comps_[CompKey(mod_id, comp_idx)];
    if (is_shadow || rtv_count == 0) {
        ++c.shadow_draws;
    } else if (rtv_count == 1) {
        ++c.vel_draws;
    } else {
        ++c.base_draws;
        const uint16_t sr = (uint16_t)(stencil_ref & 0xFFFFu);
        bool seen_sr = false;
        for (uint8_t i = 0; i < c.stencil_count; ++i)
            if (c.stencil_vals[i] == sr) {
                seen_sr = true;
                break;
            }
        if (!seen_sr && c.stencil_count < 6) c.stencil_vals[c.stencil_count++] = sr;
    }
    if (replaced) ++c.replaced_draws;
    if (pso_hash) {
        bool seen_pso = false;
        for (uint8_t i = 0; i < c.pso_count; ++i)
            if (c.pso_vals[i] == pso_hash) {
                seen_pso = true;
                break;
            }
        if (!seen_pso && c.pso_count < 8) c.pso_vals[c.pso_count++] = pso_hash;
    }
}

void LiveMonitor::PushEventLocked(
    MonitorEventKind kind, int mod_id, int comp_idx, uint32_t frame, const char* detail)
{
    const size_t k = (size_t)kind;
    if (k < (size_t)MonitorEventKind::Count) ++counts_[k];

    MonitorEvent& e = ring_[ring_head_];
    e.frame = frame;
    e.kind = kind;
    e.mod_id = mod_id;
    e.comp_idx = comp_idx;

    SYSTEMTIME st;
    GetLocalTime(&st);
    sprintf_s(e.stamp, "%02u:%02u:%02u.%03u", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    snprintf(e.detail, sizeof(e.detail), "%s", detail ? detail : "");

    ring_head_ = (ring_head_ + 1) % kRingSize;
    if (ring_count_ < kRingSize) ++ring_count_;
}

void LiveMonitor::NoteEvent(MonitorEventKind kind, int mod_id, int comp_idx, const char* fmt, ...)
{
    if (!active_.load(std::memory_order_relaxed)) return;
    char msg[192] = {};
    if (fmt) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(msg, sizeof(msg), fmt, ap);
        va_end(ap);
    }
    std::lock_guard l(mtx_);
    PushEventLocked(kind, mod_id, comp_idx, g_frame_id, msg);
}

void LiveMonitor::EndFrame(uint32_t frame_id, bool focused)
{
    if (!active_.load(std::memory_order_relaxed)) return;
    RefreshWatches();

    bool take_snapshot = false;
    {
        const bool hk = focused && (GetAsyncKeyState(VK_MULTIPLY) & 0x8000) != 0;
        if (hk && !prev_hotkey_) take_snapshot = true;
        prev_hotkey_ = hk;
    }

    {
        std::lock_guard l(mtx_);
        last_frame_id_ = frame_id;

        const uint64_t pq_same = g_present_stats.presentq_same.load(std::memory_order_relaxed);
        const uint64_t pq_diff = g_present_stats.presentq_diff.load(std::memory_order_relaxed);
        if (pq_diff > prev_pq_diff_)
            framegen_on_ = true;
        else if (pq_same > prev_pq_same_)
            framegen_on_ = false;
        prev_pq_same_ = pq_same;
        prev_pq_diff_ = pq_diff;

        for (auto& kv : cur_comps_) {
            const uint64_t key = kv.first;
            MonitorCompFrame& cur = kv.second;
            cur.stencil_sig = ComputeStencilSig(cur);

            const int mod_id = (int)(uint32_t)(key >> 32);
            const int comp_idx = (int)(uint32_t)(key & 0xFFFFFFFFu);

            auto pit = prev_comps_.find(key);
            if (pit != prev_comps_.end()) {
                const MonitorCompFrame& prev = pit->second;
                const uint32_t stab = ++comp_stable_[key];
                if (stab >= 3) {
                    const bool draw_changed = (prev.base_draws != cur.base_draws) || (prev.vel_draws != cur.vel_draws);
                    const bool stencil_changed =
                        (prev.base_draws > 0 && cur.base_draws > 0 && prev.stencil_sig != cur.stencil_sig);
                    const uint32_t last_f = comp_last_flap_[key];
                    const bool rate_ok = (last_f == 0) || (frame_id >= last_f + 4);

                    if (draw_changed) {
                        ++comp_flaps_[key];
                        if (rate_ok) {
                            comp_last_flap_[key] = frame_id;
                            char buf[192];
                            sprintf_s(buf, "base %u->%u vel %u->%u shd %u->%u", (unsigned)prev.base_draws,
                                (unsigned)cur.base_draws, (unsigned)prev.vel_draws, (unsigned)cur.vel_draws,
                                (unsigned)prev.shadow_draws, (unsigned)cur.shadow_draws);
                            PushEventLocked(MonitorEventKind::CompFlap, mod_id, comp_idx, frame_id, buf);
                        } else {
                            ++counts_[(size_t)MonitorEventKind::CompFlap];
                        }
                    } else if (stencil_changed) {
                        ++comp_flaps_[key];
                        if (rate_ok) {
                            comp_last_flap_[key] = frame_id;
                            const std::string sp = FormatStencils(prev);
                            const std::string sc = FormatStencils(cur);
                            char buf[192];
                            sprintf_s(buf, "stencil [%s]->[%s] (base=%u pso=%u->%u)", sp.c_str(), sc.c_str(),
                                (unsigned)cur.base_draws, (unsigned)prev.pso_count, (unsigned)cur.pso_count);
                            PushEventLocked(MonitorEventKind::StencilFlap, mod_id, comp_idx, frame_id, buf);
                        } else {
                            ++counts_[(size_t)MonitorEventKind::StencilFlap];
                        }
                    }
                }
            } else {
                comp_stable_[key] = 1;
            }
            cur.total_flaps = comp_flaps_[key];
            cur.stable_frames = comp_stable_[key];
            cur.last_flap_frame = comp_last_flap_[key];
        }

        // Detect an on-screen component that completely disappeared for a frame while its mod remained on screen.
        for (const auto& pkv : prev_comps_) {
            const uint64_t key = pkv.first;
            if (cur_comps_.find(key) != cur_comps_.end()) continue;
            const MonitorCompFrame& prev = pkv.second;
            const int mod_id = (int)(uint32_t)(key >> 32);
            const int comp_idx = (int)(uint32_t)(key & 0xFFFFFFFFu);
            if (prev.base_draws > 0 && comp_stable_[key] >= 3 && mod_id >= 0 && mod_id < (int)Mods().Count() &&
                Mods().OnScreen(mod_id)) {
                ++comp_flaps_[key];
                const uint32_t last_f = comp_last_flap_[key];
                if (last_f == 0 || frame_id >= last_f + 4) {
                    comp_last_flap_[key] = frame_id;
                    char buf[192];
                    sprintf_s(buf, "DROPPED base %u->0 vel %u->0 (mod still on screen)", (unsigned)prev.base_draws,
                        (unsigned)prev.vel_draws);
                    PushEventLocked(MonitorEventKind::CompFlap, mod_id, comp_idx, frame_id, buf);
                } else {
                    ++counts_[(size_t)MonitorEventKind::CompFlap];
                }
            }
            comp_stable_.erase(key);
        }

        prev_comps_.swap(cur_comps_);
        cur_comps_.clear();
    }

    if (take_snapshot) {
        SaveSnapshot("Numpad *");
        MessageBeep(MB_OK);
    }
}

MonitorSnapshotView LiveMonitor::CopyView() const
{
    MonitorSnapshotView v;
    v.active = active_.load(std::memory_order_relaxed);
    v.show_osd = show_osd_.load(std::memory_order_relaxed);
    std::lock_guard l(mtx_);
    v.framegen_on = framegen_on_;
    v.frame_id = last_frame_id_;
    v.comps = prev_comps_;
    v.last_snapshot_path = last_snapshot_path_;
    for (size_t i = 0; i < (size_t)MonitorEventKind::Count; ++i) {
        v.counts[i] = counts_[i];
        v.total_anomalies += counts_[i];
    }
    v.events.reserve(ring_count_);
    for (size_t i = 0; i < ring_count_; ++i) {
        const size_t idx = (ring_head_ + kRingSize - 1 - i) % kRingSize;
        v.events.push_back(ring_[idx]);
    }
    return v;
}

std::string LiveMonitor::SaveSnapshot(const char* trigger)
{
    ModSetRef set_ref;
    const MonitorSnapshotView v = CopyView();
    const std::wstring wpath = GameDir() + L"wwmi_monitor_snapshot.txt";
    FILE* f = nullptr;
    if (_wfopen_s(&f, wpath.c_str(), L"w") != 0 || !f) {
        const std::string err = "failed to write " + Utf8(wpath);
        std::lock_guard l(mtx_);
        last_snapshot_path_ = err;
        return err;
    }

    auto onoff = [](bool b) { return b ? "ON" : "off"; };
    std::fprintf(f, "WWMI-DX12 Live Monitor Snapshot\n");
    std::fprintf(f, "Time: %s | Build: %s %s | Frame: %u | Trigger: %s\n", TextStamp().c_str(), WWMI_VERSION,
        WWMI_BUILD_SHA, v.frame_id, trigger ? trigger : "manual");
    std::fprintf(f, "FrameGen: %s (presentq same=%llu diff=%llu) | frame_end_step=%s\n\n",
        v.framegen_on ? "ON (separate present queue)" : "OFF/same-queue",
        (unsigned long long)g_present_stats.presentq_same.load(std::memory_order_relaxed),
        (unsigned long long)g_present_stats.presentq_diff.load(std::memory_order_relaxed),
        onoff(g_present_toggles.frame_end_step));

    std::fprintf(f, "ACTIVE TOGGLES\n");
    std::fprintf(f, "  decensor=%s  hide_char_outlines=%s  dhash_filters=%s\n", onoff(g_settings.decensor),
        onoff(g_settings.hide_char_outlines), onoff(g_tex_toggles.dhash_filters));
    std::fprintf(f, "  sk_run_passes=%s  sk_freeze=%s  drain_on_dispatch_close=%s  shadow_unwidened=%s  game_batches=%s\n",
        onoff(g_draw_toggles.sk_run_passes), onoff(g_sk_toggles.freeze), onoff(g_sk_toggles.drain_on_dispatch_close),
        onoff(g_sk_toggles.shadow_unwidened), onoff(g_sk_toggles.game_batches));
    std::fprintf(f, "  sk_drains: disp=%u  draw_fallback=%u\n",
        g_sk_stats.disp_drains.load(std::memory_order_relaxed), g_sk_stats.draw_drains.load(std::memory_order_relaxed));
    std::fprintf(f, "  skel_copies=%s  skel_copies_one=%s  merged_bone_cb=%s\n", onoff(g_draw_toggles.skel_copies),
        onoff(g_draw_toggles.skel_copies_one), onoff(g_draw_toggles.merged_bone_cb));
    std::fprintf(f, "  shadow_vanilla=%s  shadow_via_claim=%s  debug=%d\n\n", onoff(g_draw_toggles.shadow_vanilla),
        onoff(g_draw_toggles.shadow_via_claim), g_settings.debug);

    std::fprintf(f, "ANOMALY TOTALS (total=%llu)\n", (unsigned long long)v.total_anomalies);
    for (size_t i = 0; i < (size_t)MonitorEventKind::Count; ++i)
        std::fprintf(f, "  %-14s %llu\n", KindName((MonitorEventKind)i), (unsigned long long)v.counts[i]);
    std::fprintf(f, "\n");

    std::fprintf(f, "ON-SCREEN MODS & COMPONENTS\n");
    const size_t mod_count = Mods().Count();
    for (size_t dm = 0; dm < mod_count; ++dm) {
        if (!Mods().OnScreen((int)dm)) continue;
        const std::string ns = Utf8(Mods().At((int)dm).wcl_ns);
        std::fprintf(f, "  [mod %zu] %s (enabled=%d)\n", dm, ns.c_str(), (int)Mods().GeomEnabled((int)dm));
        for (size_t i = 0; i < Comps().Count(); ++i) {
            const MergedComp& mc = Comps().At(i);
            if (mc.mod_id != (int)dm) continue;
            auto it = v.comps.find(CompKey(mc.mod_id, mc.comp_idx));
            const MonitorCompFrame cf = it != v.comps.end() ? it->second : MonitorCompFrame{};
            const std::string st = FormatStencils(cf);
            std::fprintf(f,
                "    comp %-2d fi=%-7u n=%-6u | base=%-2u vel=%-2u shd=%-2u rep=%-2u pso=%-2u stencil=[%s] flaps=%u "
                "| iso=%c%c%c\n",
                mc.comp_idx, mc.first_index, mc.match_count, (unsigned)cf.base_draws, (unsigned)cf.vel_draws,
                (unsigned)cf.shadow_draws, (unsigned)cf.replaced_draws, (unsigned)cf.pso_count, st.c_str(),
                cf.total_flaps, mc.hide ? 'H' : '-', mc.vanilla ? 'V' : '-', mc.freeze ? 'F' : '-');
        }
    }
    std::fprintf(f, "\n");

    std::fprintf(f, "RECENT ANOMALIES (%zu, oldest -> newest)\n", v.events.size());
    for (size_t i = v.events.size(); i > 0; --i) {
        const MonitorEvent& e = v.events[i - 1];
        std::fprintf(f, "  [%s] f=%-8u %-12s mod=%-3d comp=%-2d | %s\n", e.stamp, e.frame, KindName(e.kind), e.mod_id,
            e.comp_idx, e.detail);
    }

    std::fclose(f);
    const std::string saved = Utf8(wpath);
    {
        std::lock_guard l(mtx_);
        last_snapshot_path_ = saved;
        snapshot_toast_until_ms_ = GetTickCount64() + 3000;
    }
    logger::write("MONITOR-SNAPSHOT saved '%s' (trigger=%s, anomalies=%llu)", saved.c_str(),
        trigger ? trigger : "manual", (unsigned long long)v.total_anomalies);
    return saved;
}

void LiveMonitor::DrawOsd()
{
    if (!active_.load(std::memory_order_relaxed) || !show_osd_.load(std::memory_order_relaxed)) return;
    const MonitorSnapshotView v = CopyView();
    const uint64_t now_ms = GetTickCount64();
    uint64_t toast_until = 0;
    {
        std::lock_guard l(mtx_);
        toast_until = snapshot_toast_until_ms_;
    }

    const ImVec4 header_col = v.total_anomalies == 0 ? ImVec4{ 0.5f, 1.0f, 0.5f, 1.0f }
                                                     : ImVec4{ 1.0f, 0.45f, 0.35f, 1.0f };
    ImGui::TextColored(header_col, "WWMI Monitor [A30] | FG:%s | [Numpad *] Snapshot", v.framegen_on ? "ON" : "OFF");

    const uint64_t flap_n =
        v.counts[(size_t)MonitorEventKind::CompFlap] + v.counts[(size_t)MonitorEventKind::StencilFlap];
    const uint64_t sk_n = v.counts[(size_t)MonitorEventKind::SkOrder] + v.counts[(size_t)MonitorEventKind::SkWait] +
        v.counts[(size_t)MonitorEventKind::RelocDecline];
    const uint64_t tex_n = v.counts[(size_t)MonitorEventKind::TexFlip] +
        v.counts[(size_t)MonitorEventKind::TexFlicker] + v.counts[(size_t)MonitorEventKind::TexNoSwap];
    const uint64_t shd_n = v.counts[(size_t)MonitorEventKind::ShadowMiss];

    if (v.total_anomalies == 0) {
        ImGui::TextColored({ 0.7f, 1.0f, 0.7f, 1.0f }, "  OK (0 anomalies) | f=%u", v.frame_id);
    } else {
        ImGui::TextColored({ 1.0f, 0.85f, 0.3f, 1.0f }, "  Flap:%llu  Sk:%llu  Tex:%llu  Shd:%llu  | f=%u",
            (unsigned long long)flap_n, (unsigned long long)sk_n, (unsigned long long)tex_n,
            (unsigned long long)shd_n, v.frame_id);
        if (!v.events.empty()) {
            const MonitorEvent& latest = v.events.front();
            ImGui::TextColored({ 1.0f, 0.65f, 0.55f, 1.0f }, "  Last: %s m%d c%d %s", KindName(latest.kind),
                latest.mod_id, latest.comp_idx, latest.detail);
        }
    }
    if (now_ms < toast_until)
        ImGui::TextColored({ 0.4f, 0.95f, 1.0f, 1.0f }, "  Snapshot saved -> wwmi_monitor_snapshot.txt");
}
