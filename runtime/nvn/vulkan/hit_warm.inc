// The damage variants made ahead: parts of Link (and of enemies) vanished for a moment when he took a hit.
// The frame something is hit, the game swaps the programs of all its meshes for ones with the red flash, never drawn before:
// Link's 21 took the driver 10-230 ms each on an Adreno 830, their draws skipped meanwhile - he lost his body, arms or legs
// for 22 frames the first time, and was gone for 2 with every one of them already in the pipeline cache.
// The game hands over all of a material's programs when it loads the model, long before, and which one is the damage variant
// can be told then (../hit_variant.h); it is drawn with the same state. So once a mesh of the 3D scene is drawn with a ready
// pipeline, that variant's program and pipeline are made too, one at a time, on the warm lane (nice 10, the memory guard).
// Not covered: the see-through variants Link is drawn with when the camera is right behind him (other targets and state).
// On for Adreno (Qualcomm's driver and Turnip), PanVK, and Arm's own driver up to r32. LARECOMP_HIT_WARM=0 / 1: off / on, on
// any GPU. Off on Arm's newer drivers: none of ours to test on, and a compile that hangs (Mali-G925 r49p1) would hold the lane
// for good - one at a hit holds only the draws that need it.
// Included from runtime/nvn/vulkan/exec.c (#ifdef __ANDROID__). Render thread only, but for the builds on the lane.
#include "../hit_variant.h"

enum { HW_MAX = 1024 };
typedef struct {
    NvnShaderStage s[2];
    uint64_t check;       // (what the variant's code was when the game set it)
    ShaderKey vkey, fkey;
    PipeKey k;            // the drawn pipeline's: prog and write_mask are the variant's own
    uint32_t chmask;
    Prog *pr;             // the variant's program, once asked for
    bool body;            // (hit_warm_first: a part of Link or of an enemy, first in line)
} HwEnt;
static HwEnt *hw_ent[HW_MAX];  // (a ring)
static unsigned hw_head, hw_n;
static unsigned hw_made, hw_had, hw_dropped, hw_logged;
static uint64_t hw_t0;
static bool log_skips(void);  // (exec.c, LARECOMP_LOG_SKIPS)

static bool hit_warm_arm(void) {  // (Arm's own driver, up to r32)
    extern int vk_driver_arm_major(void);
    int r = vk_driver_is_mali() ? vk_driver_arm_major() : -1;
    return r > 0 && r <= 32;
}

static bool hit_warm_on(void) {
    static int on = -1;
    if (on < 0) {
        extern bool vk_driver_is_qualcomm(void);
        extern bool vk_driver_is_turnip(void);
        extern bool vk_driver_is_panvk(void);
        const char *e = getenv("LARECOMP_HIT_WARM");
        on = e && *e ? atoi(e) != 0 : (vk_driver_is_qualcomm() || vk_driver_is_turnip() || vk_driver_is_panvk() ||
                                       hit_warm_arm());
        if (g_vk.exec_stats || sync_shaders()) on = 0;
        LOG("[hit-warm] %s (LARECOMP_HIT_WARM)\n", on ? "on" : "off");
    }
    return on > 0;
}

// They wait for less memory than the other things made ahead (warm_mem_floor_mb: 1280 MB free): they are few, needed at the
// first hit anyway, and our 8 GB phone (Mali-G68, PanVK) has about 1.0 GB free in the world - with that floor none was made.
// With the 177 of them made, the process was no larger.
static bool hit_warm_mem_ok(void) {
    static uint32_t floor_mb;
    if (!floor_mb) {
        const char *e = getenv("LARECOMP_WARM_MEM_MB");
        floor_mb = e && *e ? warm_mem_floor_mb() : 640u;
        if (!floor_mb) floor_mb = 1;
    }
    return warm_mem_avail_mb() >= floor_mb;
}

// Arm's own driver compiles slowly: on a Mali-G68 (r32p1), one at a time once the workers were idle, his were made 22 to 43 s
// into the world, and a third of the hits came before that. So there the variants of his meshes don't wait for the workers to
// be idle: they are made by the translator and the workers, eight at once, some 50 of 60 ms. They take their turn in the queue
// (what a draw lacks is moved to its head: build_bump): put first, the scene was still filling in for up to 6 s after the
// fade-in. Where pipelines are compiled one at a time (vk_compile_lock.h) they do go first, or a hit came before them.
static bool hit_warm_first(void) {
    static int on = -1;
    if (on < 0) on = hit_warm_on() && (hit_warm_arm() || vk_compile_lock_on());
    return on > 0;
}
static bool hit_warm_now(const HwEnt *e) { return e->body; }

// A mesh drawn with np's program and pp, ready: np's damage variant is noted, once for each pipeline (pp->hit_fs).
static void hit_warm_note(const NvnProgram *np, Pipe *pp, const ShaderKey *vkey, const ShaderKey *fkey) {
    uint64_t fs = np->hit[1].code_addr;
    int slot = !pp->hit_fs[0] ? 0 : 1;
    if (pp->hit_fs[slot] || !hit_warm_on()) return;
    pp->hit_fs[slot] = fs;
    if (hw_n == HW_MAX) return;
    HwEnt *e = calloc(1, sizeof *e);
    if (!e) return;
    memcpy(e->s, np->hit, sizeof e->s);
    e->check = np->hit_check;
    e->vkey = *vkey, e->fkey = *fkey;
    e->k = pp->k;
    e->chmask = st.channel_mask;
    for (int i = 0; i < 8; i++)
        if (i >= st.rt.ncolor || !st.rt.color[i]) e->chmask &= ~(0xFu << (i * 4));
    if (!hw_n) hw_t0 = plat_now_ns();
    // There Link's and the enemies' go before the scenery's, three times as many. Theirs have bone indices (an integer attribute);
    // the rigid parts don't, but no vertex colour either (attribute 12), and nearly all of the scenery has that. Not before the
    // one being made.
    if (hit_warm_first()) {
        const uint32_t attrs = pp->k.prog->vi->attr_mask;
        e->body = !(attrs >> 12 & 1);
        for (int i = 0; i < 16; i++)
            if (vkey->attr_kind[i] && (attrs >> i & 1)) e->body = true;
    }
    unsigned at = hw_n++;
    for (; e->body && at; at--) {
        HwEnt *b = hw_ent[(hw_head + at - 1) % HW_MAX];
        if (b->body || b->pr) break;
        hw_ent[(hw_head + at) % HW_MAX] = b;
    }
    hw_ent[(hw_head + at) % HW_MAX] = e;
}

static void hit_warm_drop(unsigned i, unsigned *count) {  // (the i-th in line)
    free(hw_ent[(hw_head + i) % HW_MAX]);
    for (; i; i--) hw_ent[(hw_head + i) % HW_MAX] = hw_ent[(hw_head + i - 1) % HW_MAX];
    hw_ent[hw_head] = NULL;
    hw_head = (hw_head + 1) % HW_MAX;
    hw_n--;
    (*count)++;
}

// The variant's program, as get_program would make it at its first draw. False: not now.
static bool hit_warm_program(HwEnt *e) {
    uint64_t h = prog_cache_key_hash(e->s[0].code_addr, e->s[1].code_addr, &e->vkey, &e->fkey);
    Prog *p = pw_cache_find(&prog_cache, h);
    if (p) { e->pr = prog_used(p); return true; }
    p = calloc(1, sizeof *p);
    if (!p) return false;
    for (int i = 0; i < 2; i++) {
        p->code[i] = e->s[i].code_addr;
        p->cmax[i] = e->s[i].const_offset ? e->s[i].const_offset : 0x10000;
        p->const_bytes[i] = e->s[i].const_offset ? e->s[i].const_size : 0;
    }
    p->fs_hash = hmix(1469598103934665603ull, (const void *)(uintptr_t)(p->code[1] + 0x30), 0x200);
    p->vkey = e->vkey;
    p->fkey = e->fkey;
    p->fkey.emulate_linear_inputs = vk_driver_is_mali() && strstr(g_vk.props.deviceName, "Mali-G1-Ultra") &&
            maxwell_screen_linear_mask((const uint8_t *)(uintptr_t)p->code[1], p->cmax[1]);
    bool stored = false;
    if (prog_meta_allowed(p)) {
        p->meta_key_ok[0] = prog_compute_vs_meta_key(p, current_trans_flags(STAGE_VERTEX), current_trans_flags(STAGE_FRAGMENT),
                                                     &p->meta_h1[0], &p->meta_h2[0]);
        stored = p->meta_key_ok[0] && prog_meta_exists(p->meta_h1[0], p->meta_h2[0]);
    }
    // (translated before: read on the lane; else translated by the translator, which is idle - hit_warm_step)
    if (hit_warm_now(e)) {
        const bool first = vk_compile_lock_on();
        if (first) atomic_store(&p->urgent, 1);
        run_translate_ex(stored ? prog_fast_or_translate : translate_program, p, first);
    } else if (stored) {
        if (!warm_lane_enqueue(prog_fast_or_translate, p)) { free(p); return false; }
    } else {
        run_translate_ex(translate_program, p, false);
    }
    vk_object_slot(&prog_cache, h)->object = p;
    atomic_store(&program_keys, prog_cache.count);
    e->pr = prog_used(p);
    return true;
}

// Its pipeline: the drawn one's key with the variant's program. 1: being made, 0: there already or not to be made, -1: not now.
static int hit_warm_pipeline(HwEnt *e) {
    Prog *pr = e->pr;
    if (atomic_load(&pr->state) != 1 || !pr->layout) return 0;
    PipeKey *k = &e->k;
    if (!g_vk.dyn_vi && pr->vi->attr_mask != k->attr_mask) return 0;  // (other vertex attributes: not the same state after all)
    k->prog = pr;
    for (uint32_t i = 0; i < k->ncolor && i < 8; i++)
        if (k->color[i] != VK_FORMAT_UNDEFINED)
            k->write_mask[i] = ((pr->fs_out_mask >> (i * 4)) & 0xF) ? (e->chmask >> (i * 4)) & 0xF : 0;
    uint64_t ph = hash_words(0xcbf29ce484222325ull, k, sizeof *k);
    if (!ph) ph = 1;
    if (pw_cache_find(&pipe_cache, ph)) return 0;
    Pipe *pp = calloc(1, sizeof *pp);
    if (!pp) return -1;
    pp->k = *k;
    pp->used_s = g_exec_s;
    pp->seq = vk_pending_seq();
    if ((pp->body = hit_warm_now(e))) run_job_ex(build_pipeline, pp, vk_compile_lock_on());
    else if (!warm_lane_enqueue(build_pipeline, pp)) { free(pp); return -1; }
    vk_object_slot(&pipe_cache, ph)->object = pp;
    atomic_store(&pipeline_keys, pipe_cache.count);
    prog_used(pr);
    return 1;
}

// The next step of the i-th in line. True: it left the line.
static bool hit_warm_step(unsigned i) {
    HwEnt *e = hw_ent[(hw_head + i) % HW_MAX];
    if (e->pr) {
        if (!atomic_load(&e->pr->state)) {
            if (hit_warm_now(e) && vk_compile_lock_on()) prog_bump(e->pr);  // (as a draw that lacks it would)
            return false;
        }
        int r = hit_warm_pipeline(e);
        if (r < 0) return false;
        if (r && log_skips())
            LOG("[hit-warm] vs %llx fs %llx after %.1f s, %u in line\n", (unsigned long long)e->s[0].code_addr,
                (unsigned long long)e->s[1].code_addr, (plat_now_ns() - hw_t0) / 1e9, hw_n - 1);
        hit_warm_drop(i, r ? &hw_made : &hw_had);
        return true;
    }
    int keep = pipe_keep();
    if (keep > 0 && atomic_load(&live_gpipes) + 256 >= keep) return false;  // (near the limit: the ones in use come first)
    if (!hit_warm_mem_ok()) return false;
    if (!hit_warm_now(e)) {
        if (!prewarm_workers_idle()) return false;
        if (vk_compile_lock_on() && atomic_load(&compute_line_on)) return false;  // (the frame's own compute shaders first)
    }
    if (stuck_shader(e->s[1].code_addr) || nvn_hit_check(e->s) != e->check) {
        hit_warm_drop(i, &hw_dropped);  // (its build ran past the ceiling, or the model was unloaded: other bytes there now)
        return true;
    }
    hit_warm_program(e);
    return false;
}

// Once per submitted list.
static void hit_warm_tick(void) {
    if (!hw_n) {
        if (hw_made != hw_logged) {
            LOG("[hit-warm] %u damage variants made ahead (%u there already, %u dropped), the last batch in %.1f s\n",
                hw_made, hw_had, hw_dropped, (plat_now_ns() - hw_t0) / 1e9);
            hw_logged = hw_made;
        }
        return;
    }
    if (rt_reboot_requested()) return;
    unsigned i = !hit_warm_now(hw_ent[hw_head]) && hw_ent[hw_head]->pr;  // (one of the scenery being made: they come after it)
    for (unsigned n = i + 8; i < hw_n && i < n && hit_warm_now(hw_ent[(hw_head + i) % HW_MAX]);)
        if (!hit_warm_step(i)) i++;
    if (hw_n && !hit_warm_now(hw_ent[hw_head]) && !warm_lane_busy()) hit_warm_step(0);
}

static void hit_warm_reset(void) {  // (vk_exec_reset, the workers and the lane drained)
    while (hw_n) hit_warm_drop(0, &hw_dropped);
    hw_made = hw_had = hw_dropped = hw_logged = 0;
}
