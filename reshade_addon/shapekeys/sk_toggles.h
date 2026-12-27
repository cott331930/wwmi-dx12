#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include "../instrumentation/diag_gate.h"

struct ShapekeyToggles {
    bool freeze = false; // run the chain, zero the deltas: the morph blocker
    bool strict_owner = true;
    bool cb0_snapshot = true;
    bool u0_size_recover = true;
    bool u0_clear = true; // the Loader accumulates: u0 must start zeroed
    bool u1_clear = true; // else u1 wraps negative and the Multiplier snaps
    bool clear_barrier = true; // a UAV barrier does not order the zero copy
    bool u1_by_identity = true; // resolve u1 by declared ShapeKeyScale identity
    bool publish_cs_u0 = true;
    bool publish_shader_state = true;
    bool shader_hash_alias = true;
    bool game_batches = true; // A22: a mod's DX11 batch numbers answered with the game's (sk_batch_fix.h)
    bool drain_on_dispatch_close = true; // I4: drain shapekeys on the dispatch list before Close()
    bool shadow_unwidened = true; // shadow non-widened u0/u1 into OwnedBuffer so dispatch-close drain runs for all mods
#ifdef WWMI_DEBUG
    bool dbg_skip_vb6_bind = false; // I20: keep I1 running, skip IASetVertexBuffers(6)
    bool dbg_skip_run_lists = false; // I21: keep u0/u1 clear + RepublishBindings, skip RunLists
    bool dbg_skip_last_pass = false; // I22: run passes 1-4, skip Pass 5 (Multiplier)
    bool dbg_only_last_pass = false; // I23: skip passes 1-4, run ONLY Pass 5 (Multiplier)
#endif
};
extern ShapekeyToggles g_sk_toggles;

struct ShapekeyStats {
    std::atomic<unsigned> clear_cancelled{ 0 }; // clears cancelled so far (overlay I18)
    std::atomic<unsigned> disp_drains{ 0 }; // drains completed on dispatch list Close() (I4)
    std::atomic<unsigned> draw_drains{ 0 }; // drains completed inside DrawComponent (fallback)
    // The claim gate (CLAIMGATE) and the u0 table source (U0TABLE), counted under g_debug.
    std::atomic<unsigned> claim_ok{ 0 }; // exactly one on-screen mod declared this buffer
    std::atomic<unsigned> claim_nodecl{ 0 }; // no shapekey CALLBACK section declares this hash
    std::atomic<unsigned> claim_offscreen{ 0 }; // declared, but no claimant passed the 4-frame filter
    std::atomic<unsigned> claim_multi{ 0 }; // two on-screen mods declare it -- refused, correctly
    std::atomic<unsigned> u0tab_compute{ 0 }; // this dispatch's own compute table answered
    std::atomic<unsigned> u0tab_fallback{ 0 }; // no compute table at that param -- used the union
    std::atomic<unsigned> u0tab_none{ 0 }; // neither had anything
};
extern ShapekeyStats g_sk_stats;
