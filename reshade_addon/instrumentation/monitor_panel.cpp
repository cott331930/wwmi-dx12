// monitor_panel.cpp -- Overlay panel for A30 all-in-one live anomaly monitor & live A/B isolation.
#include "live_monitor.h"
#include "../addon/settings.h"
#include "../core/utils.h"
#include "../draw/draw_toggles.h"
#include "../mods/component_table.h"
#include "../mods/mod_registry.h"
#include "../mods/mod_set.h"
#include "../present/present_toggles.h"
#include "../shapekeys/sk_toggles.h"
#include "../textures/tex_toggles.h"
#include "../ui/overlay.h"
#include "../ui/panel_registry.h"
#include <imgui.h>
#include <algorithm>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

namespace {

std::string ShortModName(const std::wstring& wns)
{
    std::string s = Utf8(wns);
    if (s.rfind("Mods\\", 0) == 0 || s.rfind("Mods/", 0) == 0) s = s.substr(5);
    if (s.size() > 46) s = "..." + s.substr(s.size() - 43);
    return s;
}

std::string FormatStencilList(const MonitorCompFrame& c)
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

ImVec4 EventColour(MonitorEventKind k)
{
    switch (k) {
    case MonitorEventKind::CompFlap:
    case MonitorEventKind::StencilFlap: return { 1.0f, 0.4f, 0.35f, 1.0f };
    case MonitorEventKind::SkOrder:
    case MonitorEventKind::SkWait:
    case MonitorEventKind::RelocDecline: return { 1.0f, 0.75f, 0.3f, 1.0f };
    case MonitorEventKind::TexFlip:
    case MonitorEventKind::TexFlicker:
    case MonitorEventKind::TexNoSwap: return { 0.95f, 0.55f, 1.0f, 1.0f };
    case MonitorEventKind::ShadowMiss: return { 0.5f, 0.85f, 1.0f, 1.0f };
    default: return { 0.9f, 0.9f, 0.9f, 1.0f };
    }
}

void DrawAnomalyCounters(const MonitorSnapshotView& v)
{
    ImGui::Text("FrameGen: %s  |  frame_end_step: %s  |  f=%u", v.framegen_on ? "ON" : "OFF",
        g_present_toggles.frame_end_step ? "ON" : "off", v.frame_id);

    auto badge = [&](const char* label, MonitorEventKind k) {
        const uint64_t n = v.counts[(size_t)k];
        if (n > 0)
            ImGui::TextColored(EventColour(k), "%s:%llu", label, (unsigned long long)n);
        else
            ImGui::TextDisabled("%s:0", label);
    };

    badge("CompFlap", MonitorEventKind::CompFlap);
    ImGui::SameLine();
    badge("Stencil", MonitorEventKind::StencilFlap);
    ImGui::SameLine();
    badge("SkOrder", MonitorEventKind::SkOrder);
    ImGui::SameLine();
    badge("SkWait", MonitorEventKind::SkWait);

    badge("Reloc", MonitorEventKind::RelocDecline);
    ImGui::SameLine();
    badge("TexFlip", MonitorEventKind::TexFlip);
    ImGui::SameLine();
    badge("TexFlk", MonitorEventKind::TexFlicker);
    ImGui::SameLine();
    badge("NoSwap", MonitorEventKind::TexNoSwap);
    ImGui::SameLine();
    badge("ShdMiss", MonitorEventKind::ShadowMiss);
}

void DrawOnScreenModsTable(const MonitorSnapshotView& v)
{
    if (!Comps().Loaded() || Comps().Count() == 0) {
        ImGui::TextDisabled("  No geometry mods loaded.");
        return;
    }

    if (ImGui::SmallButton("Clear all isolate##mon")) {
        for (auto& e : Comps().All()) e.hide = e.vanilla = e.freeze = false;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("H=hide  V=vanilla  F=freeze");

    std::vector<int> visible_mods;
    std::set<int> seen_mods;
    for (size_t i = 0; i < Comps().Count(); ++i) {
        const MergedComp& mc = Comps().At(i);
        const bool keep = Mods().OnScreen(mc.mod_id) || mc.hide || mc.vanilla || mc.freeze;
        if (keep && seen_mods.insert(mc.mod_id).second) visible_mods.push_back(mc.mod_id);
    }

    if (visible_mods.empty()) {
        ImGui::TextDisabled("  No mod on screen.");
        return;
    }

    for (int dm : visible_mods) {
        ImGui::PushID(dm);
        const std::string label =
            (dm >= 0 && dm < (int)Mods().Count()) ? ShortModName(Mods().At(dm).wcl_ns) : "(unknown)";
        ImGui::TextColored({ 0.7f, 0.95f, 1.0f, 1.0f }, "mod %d: %s", dm, label.c_str());

        if (ImGui::SmallButton("All V")) {
            for (auto& e : Comps().All())
                if (e.mod_id == dm) e.vanilla = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("All Mod")) {
            for (auto& e : Comps().All())
                if (e.mod_id == dm) e.hide = e.vanilla = e.freeze = false;
        }

        ImGui::PushTextWrapPos(-1.0f);
        if (ImGui::BeginTable(
                "moncomps", 9, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_SizingFixedFit)) {
            ImGui::TableSetupColumn("C");
            ImGui::TableSetupColumn("H");
            ImGui::TableSetupColumn("V");
            ImGui::TableSetupColumn("F");
            ImGui::TableSetupColumn("Base");
            ImGui::TableSetupColumn("Vel");
            ImGui::TableSetupColumn("Shd");
            ImGui::TableSetupColumn("StRef");
            ImGui::TableSetupColumn("Flap");
            ImGui::TableHeadersRow();

            for (size_t i = 0; i < Comps().Count(); ++i) {
                MergedComp& mc = Comps().At(i);
                if (mc.mod_id != dm) continue;
                auto it = v.comps.find(LiveMonitor::CompKey(mc.mod_id, mc.comp_idx));
                const MonitorCompFrame cf = it != v.comps.end() ? it->second : MonitorCompFrame{};

                ImGui::PushID((int)i);
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::Text("%d", mc.comp_idx);
                ImGui::TableNextColumn();
                ImGui::Checkbox("##h", &mc.hide);
                ImGui::TableNextColumn();
                ImGui::Checkbox("##v", &mc.vanilla);
                ImGui::TableNextColumn();
                ImGui::Checkbox("##f", &mc.freeze);
                ImGui::TableNextColumn();
                ImGui::Text("%u", (unsigned)cf.base_draws);
                ImGui::TableNextColumn();
                ImGui::Text("%u", (unsigned)cf.vel_draws);
                ImGui::TableNextColumn();
                ImGui::Text("%u", (unsigned)cf.shadow_draws);
                ImGui::TableNextColumn();
                const std::string st = FormatStencilList(cf);
                ImGui::TextUnformatted(st.c_str());
                ImGui::TableNextColumn();
                if (cf.total_flaps > 0)
                    ImGui::TextColored({ 1.0f, 0.35f, 0.35f, 1.0f }, "%u", cf.total_flaps);
                else
                    ImGui::TextDisabled("0");
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::PopTextWrapPos();
        ImGui::PopID();
    }
}

void DrawQuickAbToggles()
{
    ImGui::Checkbox("FrameGen step at frame end##mon_fgstep", &g_present_toggles.frame_end_step);
    ImGui::Checkbox("Run shapekeys##mon_skrun", &g_draw_toggles.sk_run_passes);
    ImGui::Checkbox("Drain shapekeys on dispatch close##mon_skdisp", &g_sk_toggles.drain_on_dispatch_close);
    ImGui::Checkbox("Shadow non-widened shapekey u0/u1##mon_skshad", &g_sk_toggles.shadow_unwidened);
    ImGui::Checkbox("Freeze shapekeys (zero morphs)##mon_skfrz", &g_sk_toggles.freeze);
    ImGui::Checkbox("Per-copy skeletons##mon_skcopy", &g_draw_toggles.skel_copies);
    ImGui::Checkbox("Single main skeleton##mon_skone", &g_draw_toggles.skel_copies_one);
    ImGui::Checkbox("Vanilla shadows (release depth passes)##mon_shdvan", &g_draw_toggles.shadow_vanilla);
    ImGui::Checkbox("Shadow via claim##mon_shdclm", &g_draw_toggles.shadow_via_claim);
    ImGui::Checkbox("dHash texture filters##mon_dhash", &g_tex_toggles.dhash_filters);
    if (ImGui::Checkbox("Decensor##mon_decensor", &g_settings.decensor))
        g_settings.Save(L"decensor", g_settings.decensor);
}

void DrawRecentAnomalies(const MonitorSnapshotView& v)
{
    if (v.events.empty()) {
        ImGui::TextDisabled("  No anomalies recorded yet.");
        return;
    }
    const size_t show = (std::min<size_t>)(v.events.size(), 24);
    ImGui::BeginChild("MonEvents", ImVec2(0, 180), true);
    for (size_t i = 0; i < show; ++i) {
        const MonitorEvent& e = v.events[i];
        ImGui::TextColored(EventColour(e.kind), "[%s] f=%u %s m%d c%d: %s", e.stamp, e.frame,
            LiveMonitor::KindName(e.kind), e.mod_id, e.comp_idx, e.detail);
    }
    ImGui::EndChild();
}

} // namespace

void DrawMonitorPanel()
{
    ImGui::Separator();
    bool on = g_live_monitor.Active();
    if (NCheckbox("A30", "Live anomaly monitor (all-in-one)", &on)) g_live_monitor.SetActive(on);
    NHint("One switch to enable all live anomaly watches (draw/stencil flaps, shapekey order/wait, texture "
          "flips/flicker, shadow misses), show the corner OSD, and unlock live A/B isolation tools.");

    if (!on) return;

    const MonitorSnapshotView v = g_live_monitor.CopyView();

    if (NButton("A31", "Save snapshot (Numpad *)")) g_live_monitor.SaveSnapshot("A31 button");
    ImGui::SameLine();
    if (ImGui::SmallButton("Reset##mon")) g_live_monitor.Reset();

    bool osd = v.show_osd;
    if (ImGui::Checkbox("Show corner OSD when menu closed##mon_osd", &osd)) g_live_monitor.SetShowOsd(osd);

    if (!v.last_snapshot_path.empty()) ImGui::TextDisabled("Saved: %s", v.last_snapshot_path.c_str());

    DrawAnomalyCounters(v);

    if (ImGui::CollapsingHeader("On-screen mods & isolate (H/V/F)", ImGuiTreeNodeFlags_DefaultOpen))
        DrawOnScreenModsTable(v);
    if (ImGui::CollapsingHeader("Quick A/B toggles")) DrawQuickAbToggles();
    if (ImGui::CollapsingHeader("Recent anomalies")) DrawRecentAnomalies(v);
}
