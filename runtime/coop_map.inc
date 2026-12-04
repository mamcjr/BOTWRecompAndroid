// Part of runtime/coop.c (included there, same translation unit): the other players as coloured arrows on our map.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage
// Wind Recomp contributors): runtime/coop/mapicon.inc (a star stamp per player) and mapmark.inc part A (the arrows).
// The shared map markers (mapmark.inc part B) are coop_marks.inc.
//
// The game's map icon manager LD64(0x7001e17ef8) places a stamp with 0x7000d8aaa0(mgr, No, &pos, 0) (No 31 = star):
// it takes the pool's next free object LD64(mgr+0x650) and sets its position through obj->vt[0xb8](obj, &pos); moving
// it later is that call plus 0x7000d7b8e4(obj, 1) (onto the redraw list). The star is OUR ANCHOR: the game keeps its
// map-local position already rotated / scrolled / zoomed, so the arrow drawn by ui/coop_draw.mm lands where the star
// would be (the star's own picture is hidden). A star is saved with the stamps, so its height is a tag no real stamp
// has (-7777.25 - slot, the map is 2D); after the world comes up and another player is heard of, the tagged stars of
// earlier sessions are deleted with the game's own stamp delete (0x7000d7b7a4 + 0x7000d8ad10, no icon reload: that
// orphaned a quest pane). One star per player: slot = player id.
//
// RE of the map UI (upstream, 2026-11-21): star object +0x08 wrapper, wrapper +0x10 = the batched picture pane
// "P_StampIcon_00"; its parent "N_MapStampBtn_00" is the stamps' layout pane. Batch pane +0x1f0 instance count, +0x1f8
// -> visibility bytes (0xff shown) indexed by the object's +0x40. Object +0x34/+0x38: map-local x/y; layout (1280x720,
// centre origin, y up) = N_MapStampBtn_00's global matrix (pane +0x70, 3x4 row-major) times (x, y). Minimap: that pane
// is translated (510,-240) and scaled 0.9; full map: at the origin, scale 1. Rotation: minimap = Link's own arrow pane
// "N_PlayerRotate_00": the other's = theta_L + (yaw_P - yaw_L); full map (north up): yaw - 180.
// On by default (2026-12-04; it was off from 2026-11-28 until tested): Options > Co-op "Players on the map", or
// LARECOMP_COOP_MAPMARK=0 (any value but 0 forces it on). The caveat is real: a star is a stamp, so a save made while
// a partner is on our map has that star in it. What makes it safe: (1) nothing is placed until another player is heard
// of and standing in our area, so a solo game never gets one; (2) the star has a tag height no real stamp has, so it is
// never mistaken for the player's own stamps; (3) the tagged stars of earlier sessions are deleted at the first
// contact and every 5 s, and the star of a player who left or went to another area is deleted at once; (4) turning the
// option off deletes ours at once. Left behind: only a star saved by a game that closed or crashed while a partner was
// on the map; it shows as a plain star stamp until the next co-op session cleans it.
// SavageWind-Coop 0.3.0 / 0.3.5 changes to the arrows' placing are in maparrow_frame (see there); mapicon.inc itself
// did not change from 0.2.0 to 0.3.5 (the star's save handling is as ported).
#define A_MAPICON_MGR 0x7001e17ef8ull
#define A_MAPICON_PLACE 0x7000d8aaa0ull         // (x0 mgr, w1 No, x2 &Vec3f, w3 0)
#define A_MAPICON_DIRTY 0x7000d7b8e4ull         // (x0 obj, w1 1)
#define A_MAPICON_DELETE_OBJ 0x7000d7b7a4ull    // (x0 obj, w1 0): sets bit 3, unlinks it from the saved list
#define A_MAPICON_REFRESH_FREE 0x7000d8ad10ull  // (x0 mgr): refreshes the free object mgr+0x650
#define MAPICON_STAR 31
#define MAPICON_TAG_Y (-7777.25f)
#define MAPICON_SLOTS COOP_MAX_PLAYERS
#define MAP_K_MIN 0.3f  // minimap scale (local units per metre) kept in this range (seen 0.56)
#define MAP_K_MAX 1.0f

static float LDF32(uint64_t a) { float f; memcpy(&f, (const void *)(uintptr_t)a, 4); return f; }

static bool map_on(void) {  // (read every call: the menu's switch takes effect at once)
    static int env = -1;
    if (env < 0) {
        const char *e = getenv("LARECOMP_COOP_MAPMARK");
        env = !e || !*e ? -2 : atoi(e) != 0;  // -2: not set
    }
    if (env >= 0) return env;
    return !g_settings.coop_map_off;
}

static uint64_t mapicon_mem;
static struct Star {
    uint64_t obj, mgr;
    int posoff;  // where the object keeps its position (found at run time), -1 unknown
    float last[3];
} stars[MAPICON_SLOTS];
static uint32_t star_shown;  // slots with a live player this frame (bit per slot)
static float star_tag(int slot) { return MAPICON_TAG_Y - (float)slot; }
static int star_slot_of_tag(float y) {  // -1: not one of our tags
    for (int s = 0; s < MAPICON_SLOTS; s++)
        if (y == star_tag(s)) return s;
    return -1;
}
static void star_drop(struct Star *t) { t->obj = 0, t->mgr = 0, t->posoff = -1; }
static void star_drop_all(void) { for (int s = 0; s < MAPICON_SLOTS; s++) star_drop(&stars[s]); }

// Does the slot's object still hold the position we gave it? (false: reused, disabled, or freed by a rebuild)
static bool star_still_ours(const struct Star *t) {
    if (!in_window(t->obj) || t->mgr != LD64(G(A_MAPICON_MGR)) || !(LD32(t->obj + 0x3c) & 0x10)) return false;
    if (t->posoff < 0) return true;  // (offset not found: trust the stage-change drop only)
    const float *p = (const float *)(uintptr_t)(t->obj + (uint64_t)t->posoff);
    return p[0] == t->last[0] && p[2] == t->last[2];
}
static void star_find_off(struct Star *t) {  // the first 0x200 bytes of the object, 4-aligned: the last position's floats
    t->posoff = -1;
    for (int off = 0x20; off + 12 <= 0x200; off += 4) {
        const float *p = (const float *)(uintptr_t)(t->obj + (uint64_t)off);
        if (p[0] == t->last[0] && p[1] == t->last[1] && p[2] == t->last[2]) { t->posoff = off; break; }
    }
}
static bool star_is_tagged(uint64_t o, int *out_slot) {
    if (!in_window(o) || !in_window(LD64(o))) return false;
    if ((int32_t)LD32(o + 0x1c) != MAPICON_STAR) return false;
    int slot = star_slot_of_tag(LDF32(o + 0x2c));
    if (slot < 0) return false;
    if (out_slot) *out_slot = slot;
    return true;
}

// One live stamp object deleted with the game's own path (the next UI tick hides its picture and detaches its pane)
static bool star_delete(Cpu *c, uint64_t o) {
    if (!in_window(o) || !in_window(LD64(o))) return false;
    Cpu saved = *c;
    c->x[0] = o, c->x[1] = 0;
    guest_call(c, G(A_MAPICON_DELETE_OBJ));
    *c = saved;
    return true;
}
static void star_refresh_free(Cpu *c, uint64_t mgr) {
    if (!in_window(mgr)) return;
    Cpu saved = *c;
    c->x[0] = mgr;
    guest_call(c, G(A_MAPICON_REFRESH_FREE));
    *c = saved;
}

// Every tagged player star of the live stamp pool deleted (earlier sessions' stars come back with the save). The
// count, -1: no manager.
static int stars_clean_live(Cpu *c) {
    uint64_t mgr = LD64(G(A_MAPICON_MGR));
    if (!in_window(mgr)) return -1;
    uint64_t arr = LD64(mgr + 0x618);
    int cap = (int)LD32(mgr + 0x610);
    if (!in_window(arr) || cap <= 0 || cap > 1024) return 0;
    int n = 0;
    for (int i = 0; i < cap; i++) {
        uint64_t o = LD64(arr + 8 * (uint64_t)i);
        if (!in_window(o) || !(LD32(o + 0x3c) & 0x10) || !star_is_tagged(o, NULL)) continue;
        if (star_delete(c, o)) n++;
    }
    if (n) star_refresh_free(c, mgr);
    return n;
}

// A tagged star of a shown slot that has none is adopted by it; every other tagged star (a second one of a slot, one of
// a slot not shown now) is deleted. Returns how many were deleted.
static int stars_sweep(Cpu *c) {
    uint64_t mgr = LD64(G(A_MAPICON_MGR));
    if (!in_window(mgr)) return 0;
    uint64_t arr = LD64(mgr + 0x618);
    int cap = (int)LD32(mgr + 0x610);
    if (!in_window(arr) || cap <= 0 || cap > 1024) return 0;
    bool keep[MAPICON_SLOTS];
    for (int s = 0; s < MAPICON_SLOTS; s++) keep[s] = star_still_ours(&stars[s]);
    int removed = 0;
    for (int i = 0; i < cap; i++) {
        uint64_t o = LD64(arr + 8 * (uint64_t)i);
        if (!in_window(o) || !in_window(LD64(o)) || !(LD32(o + 0x3c) & 0x10)) continue;
        int slot = -1;
        if (!star_is_tagged(o, &slot)) continue;
        bool mine = false;
        for (int s = 0; s < MAPICON_SLOTS && !mine; s++) mine = keep[s] && o == stars[s].obj;
        if (mine) continue;
        if (slot >= 0 && !keep[slot] && (star_shown >> slot & 1)) {  // adopt it
            struct Star *t = &stars[slot];
            t->obj = o, t->mgr = mgr, t->posoff = 0x28, keep[slot] = true;
            memcpy(t->last, (const void *)(uintptr_t)(o + 0x28), 12);
            continue;
        }
        if (star_delete(c, o)) removed++;
    }
    if (removed) star_refresh_free(c, mgr);
    return removed;
}

// Places (first time) or moves slot `slot`'s star to pos (its height replaced by the slot's tag). False: no manager /
// no free icon.
static bool star_put(Cpu *c, int slot, const float pos_in[3]) {
    struct Star *t = &stars[slot];
    if (!mapicon_mem) mapicon_mem = (uint64_t)(uintptr_t)hle_alloc(0x20);
    if (!mapicon_mem) return false;
    if (!star_still_ours(t)) {
        int n = stars_sweep(c);
        if (n || t->obj) LOG("[coop] mapicon: pool sweep: %d extra star(s) removed%s\n", n, star_still_ours(t) ? ", an existing star adopted" : "");
    }
    float pos[3] = {pos_in[0], star_tag(slot), pos_in[2]};
    memcpy((void *)(uintptr_t)mapicon_mem, pos, 12);
    Cpu saved = *c;
    if (!star_still_ours(t)) {
        uint64_t mgr = LD64(G(A_MAPICON_MGR));
        if (!in_window(mgr)) return false;
        uint64_t obj = LD64(mgr + 0x650);
        if (!in_window(obj)) { star_refresh_free(c, mgr); obj = LD64(mgr + 0x650); }
        if (!in_window(obj)) return false;  // (pool full)
        c->x[0] = mgr, c->x[1] = MAPICON_STAR, c->x[2] = mapicon_mem, c->x[3] = 0;
        guest_call(c, G(A_MAPICON_PLACE));
        *c = saved;
        t->obj = obj, t->mgr = mgr;
        memcpy(t->last, pos, 12);
        star_find_off(t);
        LOG("[coop] mapicon: star placed (slot %d, icon %llx, position at +%#x)\n", slot, (unsigned long long)obj, t->posoff);
        return true;
    }
    uint64_t vt = LD64(t->obj);
    if (!in_window(vt) || !in_window(LD64(vt + 0xb8))) { star_drop(t); return false; }
    c->x[0] = t->obj, c->x[1] = mapicon_mem;
    guest_call(c, LD64(vt + 0xb8));
    *c = saved;
    c->x[0] = t->obj, c->x[1] = 1;
    guest_call(c, G(A_MAPICON_DIRTY));
    *c = saved;
    memcpy(t->last, pos, 12);
    return true;
}

static int map_world_frames, map_clean_wait;
static bool map_cleaned;
static void map_not_in_world(void) {  // (loading, title: the icon list is rebuilt)
    star_drop_all();
    map_world_frames = 0, map_cleaned = false, map_clean_wait = 0, star_shown = 0;
}

// Game thread, in the world: one star per other player in our area, moving with them
static void mapicon_frame(Cpu *c, uint32_t here) {
    if (map_world_frames < 60) ++map_world_frames;
    uint32_t heard = coop_net_players(10.0);
    // (the stars saved with the map by earlier sessions go on the first co-op contact, not before)
    if (!map_cleaned && map_world_frames >= 60 && heard) {
        map_cleaned = true;
        int n = stars_clean_live(c);
        star_drop_all();
        if (n > 0) {
            LOG("[coop] mapicon: %d player star(s) removed from the map cleanly (no reload)\n", n);
            map_clean_wait = 2;
            return;  // (let UI ticks hide and detach them before the fresh stars are placed)
        }
    }
    if (!map_cleaned) return;
    if (map_clean_wait > 0) { --map_clean_wait; return; }
    if (!map_on()) {  // (switched off in the menu: ours go, none is placed; the first contact's cleanup above still ran)
        bool gone = false;
        for (int s = 0; s < MAPICON_SLOTS; s++) {
            if (star_still_ours(&stars[s])) star_delete(c, stars[s].obj), gone = true;
            star_drop(&stars[s]);
        }
        if (gone) star_refresh_free(c, LD64(G(A_MAPICON_MGR)));
        star_shown = 0;
        return;
    }
    float want_pos[MAPICON_SLOTS][3];
    uint32_t shown = 0;
    for (int p = 0; p < COOP_MAX_PLAYERS; p++) {
        if (!(heard >> p & 1)) continue;
        CoopState rs;
        double age = 99;
        coop_net_view(p);
        bool have = coop_net_get_remote(&rs, &age) && age < 10.0 && rs.area == here && isfinite(rs.pos[0]) &&
                    isfinite(rs.pos[1]) && isfinite(rs.pos[2]);
        coop_net_view(-1);
        if (!have) continue;
        shown |= 1u << p;
        memcpy(want_pos[p], rs.pos, 12);
    }
    star_shown = shown;
    // (a save rewrites the icons: our object is gone and the saved copy stays as a dead star: the same cleanup as on
    // entering the world, next frame, at most every 3 s)
    for (int s = 0; s < MAPICON_SLOTS; s++) {
        if (!stars[s].obj || star_still_ours(&stars[s])) continue;
        static uint64_t last_ns;
        if (plat_now_ns() - last_ns > 3000000000ull) {
            last_ns = plat_now_ns();
            star_drop_all();
            map_cleaned = false;
            LOG("[coop] mapicon: a star of ours was replaced (a save?): cleaning the map and placing them anew\n");
            return;
        }
        break;
    }
    bool any = false;  // (extra tagged stars, e.g. two of a slot: swept every 5 s)
    for (int s = 0; s < MAPICON_SLOTS; s++) any |= star_still_ours(&stars[s]);
    if (any) {
        static uint64_t sweep_ns;
        if (plat_now_ns() - sweep_ns > 5000000000ull) {
            sweep_ns = plat_now_ns();
            int n = stars_sweep(c);
            if (n) LOG("[coop] mapicon: %d extra player star(s) found on the map: removed\n", n);
        }
    }
    for (int s = 0; s < MAPICON_SLOTS; s++) {
        struct Star *t = &stars[s];
        bool have = shown >> s & 1, ours = star_still_ours(t);
        if (!have && !ours) { star_drop(t); continue; }
        if (!have) {  // (that player is gone or in another area)
            star_delete(c, t->obj);
            star_refresh_free(c, LD64(G(A_MAPICON_MGR)));
            star_drop(t);
            LOG("[coop] mapicon: star of slot %d removed (that player is gone or in another area)\n", s);
            continue;
        }
        float dx = want_pos[s][0] - t->last[0], dz = want_pos[s][2] - t->last[2];
        if (ours && dx * dx + dz * dz < 0.25f) continue;  // (moved less than half a metre)
        if (!star_put(c, s, want_pos[s])) {
            static int said;
            if (said++ < 3) LOG("[coop] mapicon: could not place a star (no map manager or no free stamp)\n");
        }
    }
}

// ------------------------------------------------------------------ the arrows
static struct {
    volatile int seq;  // odd while written (game thread); the overlay reads between two equal even values
    int n;
    CoopMapArrow a[MAPICON_SLOTS];
} maparrows;

static void maparrows_store(const CoopMapArrow *a, int n) {
    if (!n && !maparrows.n) return;
    __atomic_add_fetch(&maparrows.seq, 1, __ATOMIC_SEQ_CST);
    if (n > 0) memcpy(maparrows.a, a, sizeof(CoopMapArrow) * (size_t)n);
    maparrows.n = n;
    __atomic_add_fetch(&maparrows.seq, 1, __ATOMIC_SEQ_CST);
}
// (any thread: the overlay) out NULL: only how many
int coop_map_arrows(CoopMapArrow *out, int max) {
    for (int tries = 0; tries < 4; tries++) {
        int s0 = __atomic_load_n(&maparrows.seq, __ATOMIC_SEQ_CST);
        if (s0 & 1) continue;
        int n = maparrows.n;
        if (n > max && out) n = max;
        if (out && n > 0) memcpy(out, maparrows.a, sizeof(CoopMapArrow) * (size_t)n);
        if (__atomic_load_n(&maparrows.seq, __ATOMIC_SEQ_CST) == s0) return n;
    }
    return 0;
}

static bool pane_named(uint64_t p, const char *name) {
    if (!in_window(p) || !in_window(LD64(p))) return false;
    return !strncmp((const char *)(uintptr_t)(p + 0xb8), name, 24);
}
static const float *pane_mtx(uint64_t p) { return (const float *)(uintptr_t)(p + 0x70); }
// Every ancestor shown? alpha: the product of their alphas (0..1).
static bool pane_shown(uint64_t p, float *alpha) {
    float a = 1;
    for (int d = 0; d < 40 && in_window(p); d++) {
        if (!(LD8(p + 0x58) & 1) || !LD8(p + 0x59)) return false;
        a *= LD8(p + 0x59) / 255.0f;
        p = LD64(p + 0x18);
    }
    *alpha = a;
    return true;
}
// Depth-first search under `root` for a pane named `name` (bounded).
static uint64_t pane_find(uint64_t root, const char *name, int depth, int *budget) {
    if (!in_window(root) || --*budget < 0) return 0;
    if (pane_named(root, name)) return root;
    if (depth <= 0) return 0;
    uint64_t head = root + 0x20, node = LD64(root + 0x28);
    for (int k = 0; k < 64 && in_window(node) && node != head; k++) {
        uint64_t r = pane_find(node - 8, name, depth - 1, budget);
        if (r) return r;
        node = LD64(node + 8);
    }
    return 0;
}
// Link's own minimap arrow pane, found from the stamps' layout pane (cached).
static uint64_t maparrow_link_pane(uint64_t layout) {
    static uint64_t from, found, last_try_ns;
    if (from == layout && pane_named(found, "N_PlayerRotate_00")) return found;
    if (from == layout && !found && plat_now_ns() - last_try_ns < 1000000000ull) return 0;
    from = layout, found = 0, last_try_ns = plat_now_ns();
    uint64_t top = layout;
    for (int d = 0; d < 8 && in_window(top) && !pane_named(top, "Pa_MapIcon_00"); d++) top = LD64(top + 0x18);
    if (!pane_named(top, "Pa_MapIcon_00")) return 0;
    int budget = 400;
    found = pane_find(top, "N_PlayerRotate_00", 8, &budget);
    LOG("[coop] maparrow: Link's map arrow pane %s (%llx)\n", found ? "found" : "NOT found", (unsigned long long)found);
    return found;
}
static float local_link_yaw(uint64_t pinfo, bool *ok) {  // degrees, write_mtx's convention
    *ok = false;
    uint64_t a = LD64(pinfo + PINFO_PLAYER);
    if (!in_window(a)) return 0;
    const float *m = (const float *)(uintptr_t)(a + ACTOR_MTX);
    if (!isfinite(m[0]) || !isfinite(m[2]) || (m[0] == 0 && m[2] == 0)) return 0;
    *ok = true;
    return atan2f(m[2], m[0]) * 180 / 3.14159265f;
}

static unsigned maparrow_logs;
static void maparrow_frame(uint64_t pinfo) {
    CoopMapArrow out[MAPICON_SLOTS];
    int n = 0;
    if (!map_on()) { maparrows_store(out, 0); return; }
    bool have_ly;
    float yaw_l = local_link_yaw(pinfo, &have_ly);
    for (int s = 0; s < MAPICON_SLOTS; s++) {
        const struct Star *t = &stars[s];
        if (!(star_shown >> s & 1) || !star_still_ours(t)) continue;
        int pid = s;
        // (with the player far off the minimap the game detaches the star's picture, +0x08 = 0, and stops updating its
        // map-local spot; the stamps' panes stay. So the last panes seen are kept for the rim pin.)
        static uint64_t last_batch;
        uint64_t o = t->obj, w = LD64(o + 8);
        bool detached = !in_window(w);
        uint64_t batch = detached ? last_batch : LD64(w + 0x10);
        if (!pane_named(batch, "P_StampIcon_00")) continue;
        uint64_t layout = LD64(batch + 0x18);
        if (!pane_named(layout, "N_MapStampBtn_00")) continue;
        if (!detached) last_batch = batch;
        uint32_t idx = LD32(o + 0x40);
        uint64_t cnt = LD64(batch + 0x1f0), vis = LD64(batch + 0x1f8);
        if (cnt == 0 || cnt > 1024 || idx >= cnt || !in_window(vis)) continue;
        if (!detached) ST8(vis + idx, 0);  // the star's own picture off (the arrow is drawn in its place)
        float alpha;
        if (!pane_shown(batch, &alpha) || alpha < 0.02f) continue;
        float lx = detached ? 0 : LDF32(o + 0x34), ly = detached ? 0 : LDF32(o + 0x38);
        if (!isfinite(lx) || !isfinite(ly)) continue;
        const float *m = pane_mtx(layout);
        float x = m[0] * lx + m[1] * ly + m[3], y = m[4] * lx + m[5] * ly + m[7];
        float sc = sqrtf(m[0] * m[0] + m[4] * m[4]);
        if (!isfinite(x) || !isfinite(y) || !(sc > 0.05f && sc < 10)) continue;
        bool mini = fabsf(m[3]) > 50 || fabsf(m[7]) > 50;
        if (!mini && (detached || fabsf(x) > 640 || fabsf(y) > 340)) continue;
        // the other player's yaw and place
        CoopState rs;
        double age = 99;
        coop_net_view(pid);
        bool have = coop_net_get_remote(&rs, &age) && age < 10.0 && isfinite(rs.yaw) && isfinite(rs.pos[0]) && isfinite(rs.pos[2]);
        coop_net_view(-1);
        float yaw_p = have ? rs.yaw : 180;
        float theta_deg, map_rot = 0;  // map_rot: the minimap's turn (degrees, CCW) from north-up
        bool rim = false, near_c = false;
        float dist_m = -1, lab_x = 0, lab_y = 0;  // (rim pin label) metres to the partner (-1 unknown), its spot
        if (!mini) theta_deg = yaw_p - 180;
        else {
            uint64_t lp = maparrow_link_pane(layout);
            float eye[3], at[3];
            if (lp && have_ly) {
                const float *lm = pane_mtx(lp);
                float theta_l = atan2f(lm[4], lm[0]) * 180 / 3.14159265f;
                theta_deg = theta_l + (yaw_p - yaw_l);
                map_rot = theta_l - (yaw_l - 180);
            } else if (cam_view(NULL, eye, at)) {
                float cam = atan2f(at[0] - eye[0], at[2] - eye[2]) * 180 / 3.14159265f;
                theta_deg = yaw_p - cam;
                map_rot = 180 - cam;
            } else {
                theta_deg = yaw_p - 180;
            }
            // Where they should be on the minimap, from the world: the game's map-local position of the star stops
            // following once it is far off the minimap. Scale (local units per metre) learnt from the star while
            // close, else 0.56 (seen: 25 m = 14).
            float me[3], pvx = 0, pvy = 0, d = 0;
            bool pred = have && player_pos(me);
            if (pred) {
                float dx = rs.pos[0] - me[0], dz = rs.pos[2] - me[2];
                d = sqrtf(dx * dx + dz * dz);
                pred = d > 1e-3f;
                if (pred) {
                    float ux = dx / d, uy = -dz / d;  // (north-up map: right = +x, up = -z)
                    float r = map_rot * 3.14159265f / 180, cs = cosf(r), sn = sinf(r);
                    pvx = ux * cs - uy * sn, pvy = ux * sn + uy * cs;
                }
            }
            if (pred) dist_m = d;
            // (SavageWind-Coop 0.3.0, 2026-12-01) The scale (local units per metre) is learnt PER SLOT, only from an
            // attached star at a sane distance, and kept in 0.3..1: one value fed by every star went far off with three
            // players and pinned a partner 2 m away on the rim.
            static float k_cal[MAPICON_SLOTS];
            float lr = sqrtf(lx * lx + ly * ly);
            if (pred && !detached && d > 10 && d < 60 && lr > 5 && lr < 80 && (lx * pvx + ly * pvy) > 0.95f * lr) {
                float kn = lr / d;
                if (kn >= MAP_K_MIN && kn <= MAP_K_MAX) k_cal[s] = k_cal[s] > 0 ? 0.9f * k_cal[s] + 0.1f * kn : kn;
            }
            float k = k_cal[s] > 0 ? k_cal[s] : 0.56f;
            k = k < MAP_K_MIN ? MAP_K_MIN : k > MAP_K_MAX ? MAP_K_MAX : k;
            // (0.3.0, "far partners stay inside the circle without flickering") The star's own spot first: it is the
            // game's own mapping (rotation, zoom, centre). The world prediction only for a detached star or a partner
            // so far (even at the smallest scale) that an attached star can only be stale. A partner ~150 m away had
            // the star's spot at 80-86 units, flipping between the circle and the rim pin every few frames: hysteresis,
            // once pinned on the rim the star's spot must come back inside 70 units (76 to leave the circle). The rim
            // pin sits at 72 (at 80 it was half outside the circle).
            static bool was_rim[MAPICON_SLOTS];
            float in_r = was_rim[s] ? 70.0f : 76.0f, rim_r = 72.0f;
            if (!detached && lr <= in_r && !(pred && d * MAP_K_MIN > 86.0f)) {
                // (the star's own spot: x, y already)
            } else if (!detached && lr > in_r) {  // (attached, off the circle: the rim, toward the star's spot)
                float ux = lx / lr, uy = ly / lr;
                x = m[3] + (m[0] * ux + m[1] * uy) * rim_r, y = m[7] + (m[4] * ux + m[5] * uy) * rim_r;
                rim = true;
                lab_x = x + (m[3] - x) * 0.36f, lab_y = y + (m[7] - y) * 0.36f;  // (the distance label, inward from the pin)
            } else if (pred && d * k > 86.0f) {  // (outside the minimap's circle: pinned on the rim, toward them)
                x = m[3] + (m[0] * pvx + m[1] * pvy) * rim_r, y = m[7] + (m[4] * pvx + m[5] * pvy) * rim_r;
                rim = true;
                lab_x = x + (m[3] - x) * 0.36f, lab_y = y + (m[7] - y) * 0.36f;
            } else if (pred) {  // (a detached star: our own prediction)
                x = m[3] + (m[0] * pvx + m[1] * pvy) * d * k, y = m[7] + (m[4] * pvx + m[5] * pvy) * d * k;
            } else {
                continue;  // (no world position: hide rather than draw it outside the circle)
            }
            was_rim[s] = rim;
            // (0.3.4, "the partner's arrow sits next to yours instead of on top") Within ~20 m the partner's arrow
            // (0.56 units per metre) lay on top of Link's own and hid it: it is pushed out from the centre, along the
            // true direction, to just clear Link's arrow, and drawn a bit smaller. Close to the partner the direction
            // from the star's spot jumps (it moves only every half metre; at 1-2 m that is a big turn), so it is the
            // direction from both positions now, eased, and held while closer than 2.5 m.
            if (!rim) {
                float vx = x - m[3], vy = y - m[7], L = sqrtf(vx * vx + vy * vy), minl = 17.0f * sc;
                if (L < minl) {
                    float ux = 0, uy = 0;
                    static float near_ang[MAPICON_SLOTS];
                    static uint64_t near_ns[MAPICON_SLOTS];
                    if (pred) {
                        float wx = m[0] * pvx + m[1] * pvy, wy = m[4] * pvx + m[5] * pvy;
                        float want = atan2f(wy, wx);
                        uint64_t tn = plat_now_ns();
                        bool fresh_n = near_ns[s] && tn - near_ns[s] < 500000000ull;
                        if (!fresh_n) near_ang[s] = want;
                        else if (d > 2.5f) {
                            float da = want - near_ang[s];
                            while (da > 3.14159265f) da -= 6.2831853f;
                            while (da < -3.14159265f) da += 6.2831853f;
                            near_ang[s] += da * (d > 6.0f ? 0.35f : 0.15f);
                        }
                        near_ns[s] = tn;
                        ux = cosf(near_ang[s]), uy = sinf(near_ang[s]);
                    } else if (L > 0.3f * sc) ux = vx / L, uy = vy / L;
                    else ux = 0, uy = 1;
                    x = m[3] + ux * minl, y = m[7] + uy * minl;
                    near_c = true;
                }
            }
        }
        CoopMapArrow *g = &out[n++];
        // (0.3.0: the minimap's arrows 14 layout pixels, the full map's 26)
        g->x = x, g->y = y, g->angle = theta_deg * 3.14159265f / 180, g->size = (mini ? 14 : 26) * sc * (near_c ? 0.8f : 1),
        g->alpha = alpha * (rim ? 0.7f : 1);
        g->tint = marker_tint(pid);
        g->pid = pid, g->rim = rim, g->dist = rim ? dist_m : -1, g->lx = lab_x, g->ly = lab_y;
        if (mini) {
            // The minimap group is moved where the game's panes are drawn (hle/widescreen.c, done in nvn/vulkan/exec.c):
            // out to the screen's edge on a screen wider than 16:9 (+151 layout units on a 20:9 phone), up to the top
            // right with the on-screen controls (+490), to the edge of a narrow screen. Our arrows are drawn apart, in
            // the plain 1280x720 layout: without the same move they sat down in the minimap's usual place, beside the
            // touch buttons, with the minimap itself up top (POCO + Savage Wind Co-op 0.3.5, 2026-12-04).
            extern float widescreen_hud_shift(float x, float y), widescreen_hud_top(float x, float y),
                widescreen_hud_anchor(float x, float y);
            float dx = widescreen_hud_shift(m[3], m[7]), dy = widescreen_hud_top(m[3], m[7]) + widescreen_hud_anchor(m[3], m[7]);
            g->x += dx, g->y += dy;
            if (rim) g->lx += dx, g->ly += dy;
        }
        static int last_mode[MAPICON_SLOTS];
        int mode = rim ? 3 : mini ? 2 : 1;
        if (mode != last_mode[s] || maparrow_logs % 120 == 0) {
            last_mode[s] = mode;
            LOG("[coop] maparrow: player %d (%s) at layout %.1f %.1f, angle %.1f, size %.1f, tint %d\n", pid,
                rim ? "minimap rim" : mini ? "minimap" : "map", g->x, g->y, theta_deg, g->size, g->tint);
        }
        maparrow_logs++;
    }
    maparrows_store(out, n);
}

static void map_frame(Cpu *c, uint64_t pinfo, uint32_t here) {
    mapicon_frame(c, here);  // (nothing happens before another player is heard of; off: only cleans up)
    maparrow_frame(pinfo);
}
static void map_reset(void) {
    map_not_in_world();
    mapicon_mem = 0;
    maparrows_store(NULL, 0);
}
