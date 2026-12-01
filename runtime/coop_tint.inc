// Part of runtime/coop.c (included there after coop_avatar.inc, same translation unit): each other player's tunic in its own colour,
// so the Links can be told apart. OFF by default: SAVAGEWIND_COOP_TINT=1 turns it on.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind Recomp
// contributors): runtime/coop/avatar.inc (model_damage_color, unit_clothes_color, hurt_flash_frame) and runtime/coop/looks.inc
// (looks_tints, looks_tint_alpha, looks_mat_is_skin, TINT). Not ported: the Kochi Dye Shop StainColor route for dyeable armor
// (armor_native_dye: it replays the model's own colour animations; here every piece takes the cloth-only tint, the reference's
// fallback for undyeable sets), the local player's own tunic (OWNTINT: our own Link, not a figure), the Options menu choice.
//
// How, and why it needs no hook: the game's model has a "uk_damage_color" uniform on every material (the one the red hurt flash
// uses, coop_avatar.inc avx_hurt_frame). For each material of each unit of the figure's model that is not skin, hair, face, eyes,
// belt or metal (tint_mat_skip) the colour is written with the unit's own virtual functions (+0xb8 count of materials, +0xd0 find a
// uniform by name, +0x158 set it), called from the game thread. The figure and its armor puppets (the clothes) are done again
// every TINT_REFRESH frames and when its player's colour, the actor or the set of armor puppets changes; not while the red hurt
// flash fades (avf[f].hurt_lit), and at once when it ends (the flash clears the colour). The player's colour is marker_tint(pid)
// of coop_looks.inc (their choice, else by player id). SAVAGEWIND_COOP_TINT_ALPHA=<0..1>: the strength (default 0.30).

#define TINT_REFRESH 60
#define TINT_UNIFORM_VT_SLOT A_SAFESTRING_VT_SLOT
static bool tint_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("SAVAGEWIND_COOP_TINT");
        on = e && *e && strcmp(e, "0");
    }
    return on;
}
static const float tint_rgb[COOP_TINT_COUNT][3] = {
    {0, 0, 0}, {0.82f, 0.10f, 0.08f}, {0.10f, 0.28f, 0.90f}, {0.08f, 0.62f, 0.16f},
    {0.92f, 0.78f, 0.08f}, {0.52f, 0.14f, 0.82f}, {0.02f, 0.02f, 0.03f}, {0.95f, 0.95f, 0.95f},
};
static float tint_alpha(int tint) {
    static float a = -1;
    if (a < 0) {
        const char *e = getenv("SAVAGEWIND_COOP_TINT_ALPHA");
        a = e && *e ? (float)atof(e) : 0.30f;
        if (!(a >= 0 && a <= 1)) a = 0.30f;
    }
    return tint == COOP_TINT_BLACK ? (a * 1.25f > 1 ? 1 : a * 1.25f) : a;
}
// Materials named Mt_<part>_...: skin, hair, face, eyes, belts and metal keep the game's colours
static bool tint_mat_skip(const char *name, int len) {
    static const char *const skip[] = {
        "Skin", "Hair", "Hairtop", "Face", "Eye", "Eyeball", "Eyeemm", "Eyelashes", "Earring", "Finger", "Lens",
        "Belt", "WaistBelt", "Upperbelt", "Metal", "Uppermetal", "Glove", "Gauntlets", "Armcover", "Jewel", "Armor",
        "UnderShirts", "kusari", "Headeemm", "Upperemm",
    };
    int i = 0, words = 0;
    while (i < len) {
        int j = i;
        while (j < len && name[j] != '_') j++;
        int w = j - i;
        words++;
        if (words > 1) {  // (after "Mt")
            for (unsigned k = 0; k < sizeof skip / sizeof *skip; k++)
                if ((int)strlen(skip[k]) == w && !memcmp(name + i, skip[k], (size_t)w)) return true;
            if (w == 4 && !memcmp(name + i, "Head", 4) && j >= len) return true;  // (Mt_Head: Link's own head)
        }
        i = j + 1;
    }
    return false;
}
static uint64_t tint_name_mem, tint_col_mem;  // (guest memory, never freed: the uniform's SafeString, the colour)
static void tint_unit(Cpu *c, uint64_t unit, const float col[4]) {
    static const float none[4] = {0, 0, 0, 0};
    uint64_t vt = in_window(unit) ? LD64(unit) : 0;
    if (!in_window(vt) || !in_window(LD64(vt + 0xb8)) || !in_window(LD64(vt + 0xd0)) || !in_window(LD64(vt + 0x158))) return;
    if (!tint_name_mem) {
        uint64_t svt = LD64(G(TINT_UNIFORM_VT_SLOT));
        if (!in_window(svt)) return;
        tint_name_mem = (uint64_t)(uintptr_t)hle_alloc(0x40);
        if (!tint_name_mem) return;
        strcpy((char *)(uintptr_t)(tint_name_mem + 0x10), "uk_damage_color");
        uint64_t s[2] = {svt + 0x10, tint_name_mem + 0x10};
        memcpy((void *)(uintptr_t)tint_name_mem, s, sizeof s);
    }
    Cpu saved = *c;
    c->x[0] = unit;
    guest_call(c, LD64(vt + 0xb8));
    int n = (int)(uint32_t)c->x[0];
    *c = saved;
    uint64_t mats = LD64(unit + 0x128);
    if (n <= 0 || n > 64 || !in_window(mats)) return;
    for (int i = 0; i < n; i++) {
        uint64_t res = LD64(mats + (uint64_t)i * 0x80), nm = in_window(res) ? LD64(res + 0x10) : 0;
        int len = in_window(nm) ? LD16(nm) : 0;
        const char *name = len > 0 && len < 64 ? (const char *)(uintptr_t)(nm + 2) : "";
        bool skip = !*name || tint_mat_skip(name, len);
        c->x[0] = unit, c->x[1] = (uint64_t)i, c->x[2] = tint_name_mem;
        guest_call(c, LD64(vt + 0xd0));
        int u = (int)(uint32_t)c->x[0];
        *c = saved;
        if (u == -1) continue;
        memcpy((void *)(uintptr_t)tint_col_mem, skip ? none : col, 16);
        c->x[0] = unit, c->x[1] = (uint64_t)i, c->x[2] = (uint64_t)(uint32_t)u, c->x[3] = tint_col_mem;
        guest_call(c, LD64(vt + 0x158));
        *c = saved;
    }
}
static void tint_actor(Cpu *c, uint64_t actor, const float col[4]) {
    uint64_t model = in_window(actor) ? LD64(actor + ACTOR_MODEL) : 0;
    if (!in_window(model) || !in_window(LD64(model + 0x40)) || (int)LD32(model + 0x38) <= 0) return;
    if (!tint_col_mem) tint_col_mem = (uint64_t)(uintptr_t)hle_alloc(0x10);
    if (!tint_col_mem) return;
    int nu = (int)LD32(model + 0x38);
    uint64_t arr = LD64(model + 0x40);
    for (int u = 0; u < nu && u < 8; u++) {
        uint64_t p = LD64(arr + (uint64_t)u * 8);
        if (in_window(p)) tint_unit(c, LD64(p), col);
    }
}

static struct { uint64_t actor, armors[COOP_ARMOR_SLOTS]; uint32_t id; int tint, frames; bool lit; } tint_fig[FIGURES];

// Figure f (after avx_frame, game thread)
static void tint_frame(Cpu *c, int f, uint64_t pinfo) {
    if (!tint_on()) return;
    typeof(tint_fig[0]) *t = &tint_fig[f];
    if (load_on || !fig[f].avatar || !fig[f].born || net_frames - fig[f].born < 6 || !owned_alive(&fig[f].o, pinfo)) {
        memset(t, 0, sizeof *t);
        return;
    }
    if (avf[f].hurt_lit) {  // (the red flash fades: it ends by clearing the colour, then the tint comes back at once)
        t->lit = true;
        return;
    }
    uint64_t actor = fig[f].o.actor, armors[COOP_ARMOR_SLOTS] = {0};
    uint32_t id = LD32(actor + PROC_ID);
    for (int i = 0; i < COOP_ARMOR_SLOTS; i++)
        if (fig[f].pup[i].o.actor && fig[f].pup[i].frames >= 6 && owned_alive(&fig[f].pup[i].o, pinfo)) armors[i] = fig[f].pup[i].o.actor;
    int tint = marker_tint(fig[f].pid);
    if (tint <= COOP_TINT_NONE || tint >= COOP_TINT_COUNT) return;
    bool need = t->lit || t->tint != tint || t->actor != actor || t->id != id || memcmp(armors, t->armors, sizeof armors) ||
                ++t->frames >= TINT_REFRESH;
    if (!need) return;
    float col[4] = {tint_rgb[tint][0], tint_rgb[tint][1], tint_rgb[tint][2], tint_alpha(tint)};
    for (int i = 0; i < COOP_ARMOR_SLOTS; i++)
        if (armors[i]) tint_actor(c, armors[i], col);
    tint_actor(c, actor, col);
    static unsigned said;
    if ((t->tint != tint || t->actor != actor) && said++ < 20)
        LOG("[coop] tint: player %d's figure in colour %d (cloth only)\n", fig[f].pid, tint);
    t->actor = actor, t->id = id, t->tint = tint, t->frames = 0, t->lit = false;
    memcpy(t->armors, armors, sizeof armors);
}
static void tint_forget(int f) { memset(&tint_fig[f], 0, sizeof tint_fig[f]); }
static void tint_reset(void) {
    memset(tint_fig, 0, sizeof tint_fig);
    tint_name_mem = tint_col_mem = 0;
}
static void tint_not_in_world(void) { memset(tint_fig, 0, sizeof tint_fig); }
