// Part of runtime/coop.c (included there before gear_read, same translation unit): the glow of the weapons the other players
// hold (the user's wish, 2026-12-01; not in the reference). A magic weapon's glow, the Master Sword's true form, the blade of a
// Guardian weapon are AS of the weapon's own actor (ChemCharge, ChemFull, OnTrueForm, On...), started by its AI, which a puppet
// has not. The overlay's weapon puppets keep their weapon's AS list (coop_weapon_as.txt: "<weapon> <AS> <AS> ..."); the sender
// sends which AS its real weapon plays (CoopGear pad[0]: 1 + the place in that list; 0: none known) and the puppet plays it.
// SAVAGEWIND_COOP_GLOW=0: off. Inert without the file.
#define GLOW_WEAPONS 96
#define GLOW_AS 40
static struct GlowRow { char name[32]; int n; char as[GLOW_AS][40]; } *glow_rows;
static int glow_n = -1;
static struct { uint64_t actor; uint8_t as; int tries; } glow_pup[8][COOP_GEAR_COUNT];  // (per figure: more than FIGURES)

static void glow_load(void) {
    const char *e = getenv("SAVAGEWIND_COOP_GLOW");
    glow_n = 0;
    FILE *f = e && !strcmp(e, "0") ? NULL : fopen(OVERLAY_DIR "/coop_weapon_as.txt", "r");
    if (!f) return;
    glow_rows = calloc(GLOW_WEAPONS, sizeof *glow_rows);
    static char line[4096];
    while (glow_rows && glow_n < GLOW_WEAPONS && fgets(line, sizeof line, f)) {
        char *save = NULL, *t = strtok_r(line, " \r\n", &save);
        if (!t || strlen(t) >= sizeof glow_rows[0].name) continue;
        struct GlowRow *r = &glow_rows[glow_n];
        memset(r, 0, sizeof *r);
        snprintf(r->name, sizeof r->name, "%s", t);
        while ((t = strtok_r(NULL, " \r\n", &save)) && r->n < GLOW_AS) snprintf(r->as[r->n++], sizeof r->as[0], "%.39s", t);
        if (r->n) glow_n++;
    }
    fclose(f);
    LOG("[coop] glow: %d weapons with AS of their own\n", glow_n);
}
static const struct GlowRow *glow_find(const char *weapon) {
    if (glow_n < 0) glow_load();
    for (int i = 0; i < glow_n; i++)
        if (!strcmp(glow_rows[i].name, weapon)) return &glow_rows[i];
    return NULL;
}
// (sender) the AS our weapon's actor plays
static uint8_t glow_read(const char *weapon, uint64_t actor) {
    const struct GlowRow *r = glow_find(weapon);
    const char *as = r && in_window(actor) ? as_layer_name(as_layer_rec(actor, 0, 0)) : "";
    for (int i = 0; r && as[0] && i < r->n; i++)
        if (!strcmp(r->as[i], as)) return (uint8_t)(i + 1);
    return 0;
}
// (receiver) figure f's gear puppet k, every frame it is up
static void glow_frame(Cpu *c, int f, int k, uint64_t actor, const char *weapon, uint8_t as, int frames) {
    const struct GlowRow *r = as ? glow_find(weapon) : NULL;
    if (f < 0 || f >= 8 || frames < 6) return;
    typeof(glow_pup[0][0]) *g = &glow_pup[f][k];
    if (g->actor != actor) memset(g, 0, sizeof *g), g->actor = actor;
    if (!r || as > r->n) return;
    const char *want = r->as[as - 1], *now = as_layer_name(as_layer_rec(actor, 0, 0));
    if (g->as == as && (!now[0] || !strcmp(now, want) || g->tries >= 3)) return;  // (a one-shot that ended is left alone)
    if (g->as != as) g->tries = 0;
    g->as = as, g->tries++;
    play_as(c, actor, want, 0, 0);
    static unsigned said;
    if (said++ < 60)
        LOG("[coop] glow: player %d's %s plays %s (was %s): %s\n", fig[f].pid, weapon, want, now[0] ? now : "-",
            as_layer_name(as_layer_rec(actor, 0, 0)));
}
