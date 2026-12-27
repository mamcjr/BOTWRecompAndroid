// Deterministic integer-divisor frame pacer for 120 Hz Mali / Android displays (1:3 = 40 FPS, 1:4 = 30 FPS).
// Pure C with zero Vulkan/Android dependencies so both vulkan/device.c and standalone unit tests include it.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define MALI_PACER_RING_SIZE 16u

typedef struct {
    uint32_t present_id;
    uint64_t target_vsync_ns;
    uint64_t queued_ns;
    uint32_t divisor;
} MaliPacerPending;

typedef struct {
    uint64_t next_vsync_ns;      // scheduled display VSync edge for the next frame (CLOCK_MONOTONIC ns)
    uint64_t vsync_period_ns;    // validated display refresh period (ns, default 8333333 at 120 Hz)
    uint64_t last_actual_ns;     // latest hardware actualPresentTime from VK_GOOGLE_display_timing
    uint32_t last_divisor;       // last integer VSync divisor (3 at 40 FPS, 4 at 30 FPS on 120 Hz)
    uint32_t last_sent_id;       // latest presentID queued via mali_pacer_next_present_ex
    uint32_t last_actual_id;     // latest presentID observed in mali_pacer_observe_present
    uint64_t frames_paced;
    uint64_t resync_late_count;
    uint64_t slip_resync_count;
    uint64_t divisor_switches;
    MaliPacerPending ring[MALI_PACER_RING_SIZE];
    uint32_t ring_head;
    uint32_t consec_slips;
    uint32_t last_slip_id;
    uint32_t phase_shift_cooldown;
    int32_t net_phase_steps;     // signed net VSync offset relative to baseline lead (decremented on -1V pullbacks)
    uint64_t phase_shift_count;
    uint64_t phase_pullback_count;
    uint32_t clean_present_streak;
    uint64_t last_now_ns;
    uint32_t high_lead_streak;
} MaliFramePacer;

static inline bool mali_pacer_valid_period(uint64_t vsync_period_ns, bool lock_120hz) {
    if (lock_120hz) return vsync_period_ns >= 7500000ull && vsync_period_ns <= 9200000ull;
    return vsync_period_ns >= 4000000ull && vsync_period_ns <= 50000000ull;
}

static inline void mali_pacer_flush_ring(MaliFramePacer *p) {
    if (!p) return;
    for (uint32_t i = 0; i < MALI_PACER_RING_SIZE; i++) p->ring[i] = (MaliPacerPending){0};
    p->ring_head = 0;
    p->consec_slips = 0;
    p->last_slip_id = 0;
    p->phase_shift_cooldown = 0;
    p->net_phase_steps = 0;
    p->clean_present_streak = 0;
    p->high_lead_streak = 0;
}

// Re-center phase and net offset across synclag transitions / scene loads while keeping hardware VSync
// anchor (last_actual_ns, vsync_period_ns) so the next frame re-anchors cleanly into [2.0*P, 3.0*P)
// without carrying warmup compile-hitch phase shifts into steady-state gameplay.
static inline void mali_pacer_recenter(MaliFramePacer *p) {
    if (!p) return;
    mali_pacer_flush_ring(p);
    p->next_vsync_ns = 0;
}

static inline void mali_pacer_reset(MaliFramePacer *p) {
    if (!p) return;
    *p = (MaliFramePacer){0};
}

typedef struct {
    uint8_t off_120_streak;
    bool disengaged;
} MaliPacerRefreshGuard;

// Keep 120 Hz 1:3 pacing engaged only while live display refresh stays near 120 Hz.
// Filters single-probe LTPO glitches while disengaging immediately on DisplayManager changes
// or sustained non-120 Hz Vulkan refresh duration reports.
static inline bool mali_pacer_refresh_guard_update(MaliPacerRefreshGuard *g, uint64_t vsync_period_ns, float live_dm_hz) {
    if (!g) return true;
    bool dm_known = live_dm_hz >= 20.0f && live_dm_hz <= 480.0f;
    bool dm_is_120 = live_dm_hz >= 108.0f && live_dm_hz <= 132.0f;
    bool vp_known = vsync_period_ns >= 4000000ull && vsync_period_ns <= 50000000ull;
    bool vp_is_120 = mali_pacer_valid_period(vsync_period_ns, true);
    if (dm_known && !dm_is_120) {
        g->off_120_streak = 3u;
        g->disengaged = true;
        return false;
    }
    if (vp_known && !vp_is_120) {
        uint8_t need = (vsync_period_ns >= 15500000ull && vsync_period_ns <= 17800000ull) ? 2u : 3u;
        if (g->off_120_streak < 255u) g->off_120_streak++;
        if (g->off_120_streak >= need) g->disengaged = true;
        return !g->disengaged;
    }
    if ((vp_known && vp_is_120) || (!vp_known && dm_known && dm_is_120)) {
        g->off_120_streak = 0;
        g->disengaged = false;
        return true;
    }
    return !g->disengaged;
}

static inline uint32_t mali_pacer_divisor(uint64_t vsync_period_ns, int target_fps) {
    if (vsync_period_ns == 0 || target_fps <= 0) return 0;
    // Exact integer divisors on ~120 Hz panels (7.8 ms .. 9.0 ms VSync period).
    if (vsync_period_ns >= 7800000ull && vsync_period_ns <= 9000000ull) {
        if (target_fps >= 38 && target_fps <= 42) return 3;
        if (target_fps >= 28 && target_fps <= 32) return 4;
        if (target_fps >= 58 && target_fps <= 62) return 2;
        if (target_fps >= 18 && target_fps <= 22) return 6;
    }
    uint64_t target_period = 1000000000ull / (uint64_t)target_fps;
    uint64_t div = (target_period + vsync_period_ns / 2) / vsync_period_ns;
    return (uint32_t)(div < 1 ? 1 : div);
}

static inline void mali_pacer_observe_present_ex(MaliFramePacer *p, uint32_t present_id, uint64_t actual_ns,
                                                 uint64_t present_margin_ns, uint64_t vsync_period_ns,
                                                 bool lock_120hz) {
    if (!p) return;
    if (mali_pacer_valid_period(vsync_period_ns, lock_120hz))
        p->vsync_period_ns = vsync_period_ns;
    else if (lock_120hz && !mali_pacer_valid_period(p->vsync_period_ns, true))
        p->vsync_period_ns = 8333333ull;
    if (!actual_ns || actual_ns <= p->last_actual_ns) return;
    p->last_actual_ns = actual_ns;
    if (present_id) p->last_actual_id = present_id;
    uint64_t P = p->vsync_period_ns;
    if (!p->next_vsync_ns || !P) return;

    // Anti-snap-back on VSync slip: advance next_vsync_ns to actual_ns if the presented frame
    // slipped past next_vsync_ns + P/2, so the next frame targets actual_ns + step_ns
    // instead of snapping back to a 2*P gap.
    if (actual_ns > p->next_vsync_ns + P / 2) {
        p->next_vsync_ns = actual_ns;
        p->slip_resync_count++;
        p->consec_slips = 0;
        p->net_phase_steps = 0;
        p->clean_present_streak = 0;
        return;
    }

    (void)present_margin_ns;
    // Track in-flight slips (when >= 1 newer frame is already queued, actual_ns < next_vsync_ns):
    // two nearby late-fence slips within (P/2, 50 ms] trigger a bounded +1 VSync phase escape
    // strictly inside the 4.5*P (37.5 ms queue-to-display) ceiling.
    uint32_t cur_div = p->last_divisor ? p->last_divisor : 3u;
    if (present_id && present_id != p->last_sent_id) {
        const MaliPacerPending *found = NULL;
        for (uint32_t i = 0; i < MALI_PACER_RING_SIZE; i++) {
            if (p->ring[i].present_id == present_id) {
                found = &p->ring[i];
                break;
            }
        }
        if (found && found->target_vsync_ns) {
            int64_t slip_ns = (int64_t)actual_ns - (int64_t)found->target_vsync_ns;
            if (slip_ns > 50000000ll) {
                p->consec_slips = 0;
                p->clean_present_streak = 0;
            } else if (slip_ns > (int64_t)(P / 2)) {
                p->clean_present_streak = 0;
                if (p->last_slip_id > 0 && present_id > p->last_slip_id && (present_id - p->last_slip_id) <= 96u)
                    p->consec_slips++;
                else
                    p->consec_slips = 1;
                p->last_slip_id = present_id;
                if (p->consec_slips >= 2 && p->phase_shift_cooldown == 0) {
                    uint32_t div = found->divisor ? found->divisor : cur_div;
                    int32_t max_steps = div >= 3u ? 2 : 1;
                    uint64_t step_ns = (uint64_t)div * P;
                    uint64_t max_lead = div >= 3u ? (step_ns + P + P / 2) : (2ull * step_ns + P);
                    bool lead_ok = !p->last_now_ns || (p->next_vsync_ns + P <= p->last_now_ns + max_lead);
                    if (p->net_phase_steps < max_steps && lead_ok) {
                        p->next_vsync_ns += P;
                        p->net_phase_steps++;
                        p->phase_shift_count++;
                        p->phase_shift_cooldown = 30u;
                        p->consec_slips = 0;
                    }
                }
            } else if (slip_ns <= (int64_t)(P / 4)) {
                if (p->last_slip_id > 0 && present_id > p->last_slip_id + 96u)
                    p->consec_slips = 0;
                // Sustained clean pacing decays net_phase_steps back toward 0 so repeated
                // scene transitions across multi-hour play never permanently saturate recovery.
                if (++p->clean_present_streak >= 120u) {
                    p->clean_present_streak = 0;
                    if (p->net_phase_steps > 0) p->net_phase_steps--;
                    else if (p->net_phase_steps < 0) p->net_phase_steps++;
                }
            }
        }
    }

    // Signed phase error of (actual_ns - next_vsync_ns) mod P in [-P/2, +P/2].
    uint64_t rem = (actual_ns >= p->next_vsync_ns)
                 ? (actual_ns - p->next_vsync_ns) % P
                 : (P - (p->next_vsync_ns - actual_ns) % P) % P;
    int64_t err = rem <= P / 2 ? (int64_t)rem : (int64_t)rem - (int64_t)P;
    int64_t mag = err < 0 ? -err : err;
    if (mag <= 250000) return;  // within 0.25 ms phase lock
    int64_t max_step = mag > (int64_t)(P / 3) ? (int64_t)(P / 3) : (int64_t)(P / 8);
    if (max_step < 1) max_step = 1;
    int64_t adj = err > max_step ? max_step : err < -max_step ? -max_step : err;
    int64_t next = (int64_t)p->next_vsync_ns + adj;
    if (next > 0) p->next_vsync_ns = (uint64_t)next;
}

static inline void mali_pacer_observe_present(MaliFramePacer *p, uint32_t present_id, uint64_t actual_ns,
                                              uint64_t vsync_period_ns, bool lock_120hz) {
    mali_pacer_observe_present_ex(p, present_id, actual_ns, 0, vsync_period_ns, lock_120hz);
}

static inline void mali_pacer_observe_actual(MaliFramePacer *p, uint64_t actual_ns, uint64_t vsync_period_ns) {
    mali_pacer_observe_present(p, p ? p->last_sent_id : 0, actual_ns, vsync_period_ns, false);
}

static inline uint64_t mali_pacer_next_present_ex(MaliFramePacer *p, uint64_t now_ns, uint64_t vsync_period_ns,
                                                  int target_fps, bool has_display_timing, uint32_t present_id,
                                                  bool lock_120hz) {
    (void)has_display_timing;
    if (!p || target_fps <= 0) return 0;
    uint64_t P = mali_pacer_valid_period(vsync_period_ns, lock_120hz)
               ? vsync_period_ns
               : (mali_pacer_valid_period(p->vsync_period_ns, lock_120hz) ? p->vsync_period_ns : 8333333ull);
    p->vsync_period_ns = P;
    uint32_t div = mali_pacer_divisor(P, target_fps);
    if (!div) return 0;
    if (p->last_divisor && p->last_divisor != div) p->divisor_switches++;
    p->last_divisor = div;
    if (present_id) p->last_sent_id = present_id;

    uint64_t step_ns = (uint64_t)div * P;
    if (p->last_now_ns > 0 && (now_ns < p->last_now_ns || now_ns - p->last_now_ns > 100000000ull)) {
        mali_pacer_flush_ring(p);
        if (now_ns < p->last_now_ns || (p->next_vsync_ns && now_ns > p->next_vsync_ns + 4ull * step_ns))
            p->next_vsync_ns = 0;
    }
    p->last_now_ns = now_ns;
    if (p->phase_shift_cooldown > 0) p->phase_shift_cooldown--;

    uint64_t min_vsync = now_ns + P / 2;
    if (!p->next_vsync_ns) {
        uint64_t anchor = 0;
        if (p->last_actual_ns > 0 && p->last_actual_ns <= min_vsync) {
            // Queue-to-display sweet spot on 120 Hz Mali (now_ns is vkQueuePresentKHR after ~16 ms RT work):
            // anchor in [2.0*P, 3.0*P) (16.7..25.0 ms q2a -> ~33..41 ms total handoff-to-display lead),
            // keeping at most 1 unpresented buffer in SurfaceFlinger while letting heavy scenes escape +1V if needed.
            uint64_t anchor_floor = (div >= 3u) ? (now_ns + 2ull * P) : (min_vsync + P / 2);
            if (anchor_floor < p->last_actual_ns) anchor_floor = min_vsync + P / 2;
            uint64_t k = (anchor_floor - p->last_actual_ns + P - 1) / P;
            anchor = p->last_actual_ns + k * P;
        } else {
            anchor = (div >= 3u) ? (now_ns + 2ull * P + P / 2) : (now_ns + step_ns);
        }
        p->next_vsync_ns = anchor;
        p->high_lead_streak = 0;
    } else {
        uint64_t cand = p->next_vsync_ns + step_ns;
        // Clock/suspend jump guard
        if (cand > now_ns + 4 * step_ns) cand = now_ns + step_ns;
        // Anti-burst resync on late frame: jump cleanly forward on the exact integer VSync lattice
        // into [1.5*P, 2.5*P) (12.5..20.8 ms q2a) at 120 Hz / 40 FPS without stacking 2+ SF buffers.
        if (cand < min_vsync) {
            uint64_t resync_floor = (div >= 3u) ? (now_ns + P + P / 2) : min_vsync;
            uint64_t k = (resync_floor - cand + P - 1) / P;
            cand += k * P;
            p->resync_late_count++;
            p->consec_slips = 0;
            p->net_phase_steps = 0;
            p->clean_present_streak = 0;
            p->high_lead_streak = 0;
        } else if (div >= 3u && cand > now_ns + step_ns + 2ull * P - P / 4) {
            // Pull back -1 VSync whenever warmup backlog pushes queue-to-display lead past 4.75*P (39.58 ms)
            // for 6 consecutive frames, freeing signed net_phase_steps headroom immediately.
            if (++p->high_lead_streak >= 6u && cand >= min_vsync + P) {
                cand -= P;
                p->high_lead_streak = 0;
                p->consec_slips = 0;
                p->clean_present_streak = 0;
                if (p->net_phase_steps > -2) p->net_phase_steps--;
                p->phase_pullback_count++;
            }
        } else {
            p->high_lead_streak = 0;
        }
        p->next_vsync_ns = cand;
    }
    if (present_id) {
        p->ring[p->ring_head++ & (MALI_PACER_RING_SIZE - 1u)] = (MaliPacerPending){
            .present_id = present_id,
            .target_vsync_ns = p->next_vsync_ns,
            .queued_ns = now_ns,
            .divisor = div,
        };
    }
    p->frames_paced++;
    // Android SurfaceFlinger displays no earlier than desiredPresentTime (strict <= V_k latch):
    // aim half a VSync before V_k (V_k - P/2) for full +/-P/2 (+/-4.17 ms at 120 Hz) phase margin.
    return p->next_vsync_ns > P / 2 ? p->next_vsync_ns - P / 2 : 0;
}

static inline uint64_t mali_pacer_next_present(MaliFramePacer *p, uint64_t now_ns, uint64_t vsync_period_ns,
                                               int target_fps, bool has_display_timing) {
    return mali_pacer_next_present_ex(p, now_ns, vsync_period_ns, target_fps, has_display_timing, 0, false);
}

// Compute the raw ADPF targetDurationNs before android.c applies its headroom margin (default 20%).
static inline uint64_t mali_pacer_adpf_target_ns(int eff_fps, int fps_mode, int env_fps, bool pace_slow,
                                                   bool follow, bool adpf30_override, bool is_mali,
                                                   bool adpf_relax, double adpf30_ms) {
    if ((env_fps < 0 && fps_mode == 5) || env_fps >= 100)
        return 8333333ull;
    if ((env_fps < 0 && fps_mode == 3) || (env_fps > 0 && env_fps <= 20))
        return 37500000ull;
    bool between_active = (env_fps < 0 && fps_mode == 4) || (env_fps >= 35 && env_fps <= 50);
    if (between_active && eff_fps >= 35 && eff_fps <= 50) {
        uint64_t period_ns = 1000000000ull / (uint64_t)eff_fps;
        return (period_ns * 11ull) / 10ull;  // 27.50 ms raw -> 22.00 ms effective @ 40 FPS
    }
    bool is_30 = ((env_fps < 0 && fps_mode == 1) && !adpf30_override) ||
                 (env_fps > 0 && env_fps <= 32) ||
                 (between_active && eff_fps > 0 && eff_fps <= 32) ||
                 (env_fps < 0 && fps_mode == 0 && follow && pace_slow);
    if (is_30) {
        if (adpf30_ms > 0.0) return (uint64_t)(adpf30_ms * 1e6);
        return (!adpf_relax || is_mali) ? 25000000ull : 37000000ull;  // upstream 25 ms default unless opt-in relax
    }
    if (adpf_relax && !is_mali && ((env_fps == 60) || (env_fps < 0 && fps_mode == 2)))
        return 19500000ull;  // 15.60 ms effective @ fixed 60 FPS on non-Mali when opt-in relax enabled
    return 16666667ull;
}

// Adaptive Late Input Latching for 40 FPS (1:3 @ 120.00 Hz) mode:
// Converts idle pre-VSync frame headroom into lower stick/gyro-to-photon latency with asymmetric
// fast-attack/slow-decay tracking and instantaneous safety clamps on spikes, compiles, or slips.
typedef struct {
    double ewma_cost_ms;
    double current_offset_ms;
    uint32_t cooldown_frames;
    uint64_t total_frames;
    uint64_t active_frames;
    uint64_t panic_clamps;
    double sum_offset_ms;
} LateLatchPacer;

static inline void late_latch_reset(LateLatchPacer *l, uint32_t cooldown_frames, bool count_panic) {
    if (!l) return;
    l->current_offset_ms = 0.0;
    if (l->cooldown_frames < cooldown_frames) l->cooldown_frames = cooldown_frames;
    if (count_panic) l->panic_clamps++;
}

static inline uint64_t late_latch_update(LateLatchPacer *l, bool eligible, double frame_period_ms,
                                         double active_cost_ms, bool had_compile_or_skip, bool pacer_slipped,
                                         double safety_guard_ms, double max_offset_ms) {
    if (!l) return 0;
    if (!eligible || frame_period_ms < 23.0 || frame_period_ms > 27.0) {
        l->current_offset_ms = 0.0;
        if (l->cooldown_frames < 8u) l->cooldown_frames = 8u;
        return 0;
    }
    double guard = safety_guard_ms > 0.0 ? safety_guard_ms : 4.5;
    double cap = max_offset_ms > 0.0 ? max_offset_ms : 7.5;
    double cost = active_cost_ms > 0.0 ? active_cost_ms : 0.0;

    l->total_frames++;
    if (l->ewma_cost_ms <= 0.0) {
        l->ewma_cost_ms = cost;
    } else if (cost > l->ewma_cost_ms) {
        l->ewma_cost_ms += (cost - l->ewma_cost_ms) * 0.50;
    } else {
        l->ewma_cost_ms += (cost - l->ewma_cost_ms) * 0.05;
    }

    if (had_compile_or_skip || pacer_slipped || frame_period_ms >= 26.0 || cost >= 21.5) {
        late_latch_reset(l, 16u, true);
        return 0;
    }
    if (l->cooldown_frames > 0u) {
        l->cooldown_frames--;
        l->current_offset_ms = 0.0;
        return 0;
    }

    double worst = l->ewma_cost_ms > cost ? l->ewma_cost_ms : cost;
    double want = 25.0 - worst - guard;
    if (want < 0.0) want = 0.0;
    if (want > cap) want = cap;

    if (want <= l->current_offset_ms) {
        l->current_offset_ms = want;
    } else {
        double next = l->current_offset_ms + 0.25;
        l->current_offset_ms = next < want ? next : want;
    }
    if (l->current_offset_ms > 0.0) {
        l->active_frames++;
        l->sum_offset_ms += l->current_offset_ms;
    }
    return (uint64_t)(l->current_offset_ms * 1e6 + 0.5);
}

// Thermal-aware closed-loop ADPF target duration controller for Mali 40 FPS (25.00 ms budget):
// Dynamically tightens effective ADPF target gently (22.0 -> 20.5 ms floor in 0.5 ms steps) ONLY
// when thermally cool (thermal_status <= 0) and rolling gpu_p95 > 24.8 ms (or non-blocking
// rt_p95 > 22.8 ms). Holds a wide deadband across [18.5, 24.8] ms so medium-heavy scenes (Korok/Zora
// at ~21..24 ms) never relax into lower GPU OPPs; backs off smoothly to 22.5..23.0 ms whenever
// thermal_status >= 1 to prevent TS=2 thermal spirals, and relaxes only on truly light plains (< 18.5 ms).
// All retarget steps are quantized (0.5 ms) and dwell-limited (40..60 frames, 1.0..1.5 s).
#define MALI_ADPF_WIN 32u

typedef struct {
    float gpu_ring[MALI_ADPF_WIN];
    float rt_ring[MALI_ADPF_WIN];
    uint32_t ring_head;
    uint32_t ring_count;
    double eff_target_ms;   // effective target after Android's 20% ADPF margin (nominal 22.0 ms @ 40 FPS)
    uint32_t tight_streak;
    uint32_t relax_streak;
    uint32_t dwell_frames;
    uint64_t retarget_down_count;
    uint64_t retarget_up_count;
    double last_gpu_p95_ms;
    double last_rt_p95_ms;
} MaliAdpfCtrl;

static inline void mali_adpf_ctrl_reset(MaliAdpfCtrl *c) {
    if (!c) return;
    *c = (MaliAdpfCtrl){.eff_target_ms = 22.0};
}

static inline double mali_adpf_ring_p95(const float *ring, uint32_t count) {
    if (!count) return 0.0;
    if (count > MALI_ADPF_WIN) count = MALI_ADPF_WIN;
    float tmp[MALI_ADPF_WIN];
    for (uint32_t i = 0; i < count; i++) {
        float v = ring[i];
        uint32_t j = i;
        while (j > 0 && tmp[j - 1] > v) {
            tmp[j] = tmp[j - 1];
            j--;
        }
        tmp[j] = v;
    }
    uint32_t idx = ((count - 1u) * 95u) / 100u;
    return (double)tmp[idx];
}

// Feed one frame's gpu_ms, non-blocking render CPU ms, and Android thermal_status (-1/0=cool, 1=light, 2+=moderate);
// returns raw targetDurationNs (pre-20% margin, so eff_target_ms / 0.80) when active at 40 FPS, or base_raw_ns.
static inline uint64_t mali_adpf_ctrl_update(MaliAdpfCtrl *c, bool active_40fps, double gpu_ms,
                                             double rt_cpu_ms, int thermal_status, uint64_t base_raw_ns) {
    if (!c) return base_raw_ns;
    if (!active_40fps) {
        if (c->ring_count != 0 || c->eff_target_ms != 22.0) mali_adpf_ctrl_reset(c);
        return base_raw_ns;
    }
    if (c->eff_target_ms < 20.5 || c->eff_target_ms > 23.5) c->eff_target_ms = 22.0;
    if (c->dwell_frames > 0u) c->dwell_frames--;

    // Reject invalid zero samples and >60 ms scene-load / compile hitches from rolling p95.
    bool gpu_ok = (gpu_ms > 0.5 && gpu_ms <= 60.0);
    bool rt_ok = (rt_cpu_ms >= 0.0 && rt_cpu_ms <= 60.0);
    if (gpu_ok && rt_ok) {
        uint32_t idx = c->ring_head++ & (MALI_ADPF_WIN - 1u);
        c->gpu_ring[idx] = (float)gpu_ms;
        c->rt_ring[idx] = (float)rt_cpu_ms;
        if (c->ring_count < MALI_ADPF_WIN) c->ring_count++;
    } else if (gpu_ms > 60.0 || rt_cpu_ms > 60.0) {
        c->tight_streak = 0;
        c->relax_streak = 0;
    }

    if (c->ring_count >= 16u) {
        double gp95 = mali_adpf_ring_p95(c->gpu_ring, c->ring_count);
        double rp95 = mali_adpf_ring_p95(c->rt_ring, c->ring_count);
        c->last_gpu_p95_ms = gp95;
        c->last_rt_p95_ms = rp95;

        if (thermal_status >= 1) {
            // Thermal back-off: arrest DVFS overdrive before hitting TS=2 throttling.
            c->tight_streak = 0;
            double th_ceil = thermal_status >= 2 ? 23.0 : 22.5;
            if (c->eff_target_ms < th_ceil) {
                c->relax_streak++;
                if (c->relax_streak >= 16u && c->dwell_frames == 0u) {
                    double next = c->eff_target_ms + 0.5;
                    if (next > th_ceil) next = th_ceil;
                    c->eff_target_ms = next;
                    c->relax_streak = 0;
                    c->dwell_frames = 40u;  // >= 1.00 s dwell
                    c->retarget_up_count++;
                }
            } else {
                c->relax_streak = 0;
            }
        } else {
            bool hot = (gp95 > 24.8) || (rp95 > 22.8);
            bool cool = (gp95 < 18.5) && (rp95 < 16.5);
            if (hot) {
                c->tight_streak++;
                c->relax_streak = 0;
                if (c->tight_streak >= 24u && c->dwell_frames == 0u && c->eff_target_ms > 20.5) {
                    double next = c->eff_target_ms - 0.5;
                    if (next < 20.5) next = 20.5;
                    c->eff_target_ms = next;
                    c->tight_streak = 0;
                    c->dwell_frames = 60u;  // >= 1.50 s dwell at 40 FPS
                    c->retarget_down_count++;
                }
            } else if (cool) {
                c->relax_streak++;
                c->tight_streak = 0;
                double ceiling = (gp95 < 16.0 && rp95 < 14.0) ? 23.5 : 23.0;
                if (c->relax_streak >= 60u && c->dwell_frames == 0u && c->eff_target_ms < ceiling) {
                    double next = c->eff_target_ms + 0.5;
                    if (next > ceiling) next = ceiling;
                    c->eff_target_ms = next;
                    c->relax_streak = 0;
                    c->dwell_frames = 40u;  // >= 1.00 s dwell on relax
                    c->retarget_up_count++;
                }
            } else {
                // Deadband [18.5 .. 24.8 ms]: zero retargeting, zero OPP-drop hunting.
                c->tight_streak = 0;
                c->relax_streak = 0;
            }
        }
    }

    // Convert effective target (post-20% margin) back to raw targetDurationNs passed to android.c.
    // Quantize cleanly to 0.5 ms effective (625 us raw) steps.
    uint64_t raw_ns = (uint64_t)((c->eff_target_ms / 0.80) * 1e6 + 0.5);
    return raw_ns ? raw_ns : base_raw_ns;
}
