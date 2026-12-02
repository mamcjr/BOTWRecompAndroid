// Part of runtime/coop.c (included there, same translation unit): Hyrule Castle (the final boss and the ending) and the
// Captured Memories.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind
// Recomp contributors): runtime/coop/castle.inc and memories.inc. coop_story.inc classifies these cutscenes as each
// player's own; the rules here replace that for the entries that are worth sharing.
//
// Hyrule Castle (all in MainField). The flow "HyruleCastle" is driven by three map event tags: BossRoom0 (entering the
// Sanctum, -254 294.8 -1033: the Blight re-fights, then Calamity Ganon, arena floor y~191 under the Sanctum), GanonDead
// (Demo145_0, the Light Bow, the Dark Beast Ganon on the field south of the castle around -254 125 560) and
// BeastGanonDead (Demo147_0, the ending Demo148_0, the save star, the title screen). Every cutscene in between is called
// by that flow itself, so only the three entries are shared as stories (class 1: the partner's game starts the same entry
// when its player is near enough, story_start_on only); the cutscenes inside stay each player's own (classes 2 and 3).
// Shared progress flags: the four Blight re-fight "dead" flags and their intro flags, the cocoon scene flag (castle_named).
// Items stay each player's own: the Light Bow (Weapon_Bow_071) and the Master Sword (Weapon_Sword_070) in the castle zones
// are never shared as pick-ups. Both players in the same castle zone: any story flag of the partner is taken there at any
// distance (castle_whole). The two bosses are shared enemies like any other (coop_enemies.inc), only the table has to
// reach farther for them (castle_enemy_radius).
// A boss-death entry the partner ran while we could not start it (dead, loading, busy) is remembered and started here later
// (castle_missed / castle_catch_up), if our own game has not done that step itself.
//
// Captured Memories: the 12 photo spots + the 13th are map actors "RememberTag"; the tag starts the flow RememberTag,
// entry "Talk_<UniqueName>" (Talk_Demo126_0 .. Talk_Demo138_0), which calls the memory (Demo309_2 / Demo<NNN>_309, the movie
// Demo<NNN>_0, for the 13th Demo309_1), sets IsPlayed_Demo<NNN>_0, lowers PictureMemory_Spot_Int (12 = none found) and
// sets PictureMemory_First1 / _Find11. The whole RememberTag entry is a shared story event (class 1) unless the partner
// has that memory already (it would count twice); the cutscenes called inside are never sent on their own (class 3). The
// memory flags are shared progress (memories_named); castle_frame_all then lowers PictureMemory_Spot_Int to
// 12 - (photo memories found) and sets First1 / Find11 like the flow does (only lowers, only while no event runs, after two
// equal readings).
//
// Everything that STARTS an event (the partner's entry, the catch-up) is behind coop_story.inc's STORY_START=1 (off by
// default: its safety rule); the rest is passive. Only polling and guest calls (no function hook).
// SAVAGEWIND_COOP_CASTLE=0 turns the castle off, SAVAGEWIND_COOP_MEMORIES=0 the memories, SAVAGEWIND_COOP_MEMORYTAG=0
// starts the partner's memory from our Link instead of from our copy of the tag.
//
// Not ported: the "own-only" wait (class 2: our game waited, in story_hold, up to CASTLE_OWN_WAIT for its own flow to call
// the cutscene and answered "not started"): story_hold is not ported (see coop_story.inc), so class 2 is simply each
// player's own here, like class 3. The "Demo712_*/Die_Castle" range for a Blight's death goes with it.
//
// Integration (see the report): castle_story_class in story_shared, castle_story_range in story_range, castle_missed and
// memories_actor in story_frame, castle_named + memories_named in named_story, castle_flag_private in named_seen,
// castle_item_own in the pouch scan, castle_whole (and beast_on) in share_event, castle_enemy_radius in enemy_seen,
// castle_frame_all(c) in net_frame, castle_reset(); the compile order: after coop_story.inc.
static bool castle_on(void) { static int on = -1; return cop_on("SAVAGEWIND_COOP_CASTLE", &on); }
static bool memories_on(void) { static int on = -1; return cop_on("SAVAGEWIND_COOP_MEMORIES", &on); }
// 1: the Sanctum and Ganon's arena below it; 2: the Dark Beast's field; 0: elsewhere (horizontal distance only).
static int castle_zone(const float p[3]) {
    if (!isfinite(p[0]) || !isfinite(p[2])) return 0;
    float sx = p[0] + 254.0f, sz = p[2] + 1061.0f, bx = p[0] + 254.0f, bz = p[2] - 560.0f;
    if (sx * sx + sz * sz < 90.0f * 90.0f) return 1;
    if (bx * bx + bz * bz < 650.0f * 650.0f) return 2;
    return 0;
}
// Both players in the same castle zone: any story flag of the partner is taken there (the caller passes a flag with no
// HashId: story, tower, quest flags)
static bool castle_whole(const float a[3], const float b[3]) {
    if (!castle_on()) return false;
    int za = castle_zone(a);
    return za && za == castle_zone(b);
}
static float castle_enemy_radius(const char *name, float def) {
    if (!castle_on()) return def;
    if (!strcmp(name, "Enemy_GanonBeast")) return 700.0f;  // (it roams the whole field: TraverseRadius 505 m)
    if (!strcmp(name, "Enemy_Ganon")) return 250.0f;
    size_t n = strlen(name);
    if (!strncmp(name, "Enemy_SiteBoss_", 15) && n > 7 && !strcmp(name + n - 7, "_Castle")) return 250.0f;
    return def;
}
// A placed actor's map flag that stays each player's own (named_seen).
static bool castle_flag_private(const char *actor) { return castle_on() && !strcmp(actor, "Weapon_Bow_071"); }
// A pouch gain that is not shared even while an acquisition is open.
static bool castle_item_own(const char *item) {
    if (!castle_on()) return false;
    if (!strcmp(item, "Weapon_Bow_071")) return true;
    if (strcmp(item, "Weapon_Sword_070")) return false;
    uint64_t pi = story_pinfo();
    float p[3];
    if (!pi) return false;
    memcpy(p, (const void *)(uintptr_t)(pi + PINFO_POS), 12);
    return castle_zone(p) != 0;
}
// Shared progress flags (named_story).
static void castle_named(void) {
    if (!castle_on()) return;
    static const char *const names[] = {
        "IsHyruleCastlePGanonWindDead", "IsHyruleCastlePGanonWaterDead", "IsHyruleCastlePGanonFireDead",
        "IsHyruleCastlePGanonElectricDead", "IsPlayed_Demo141_0", "IsPlayed_Demo141_1", "IsPlayed_Demo141_2",
        "IsPlayed_Demo141_3", "IsPlayed_Demo142_0",
    };
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) named_add(names[i], 0, UINT64_MAX);
}
// The 13 RememberTag actors in MainField (UniqueName Demo<NNN>_0, map HashId).
static const struct { int demo; uint32_t hashid; } memory_tags[] = {
    {126, 3195630366u}, {127, 1369663485u}, {128, 1771250467u}, {129, 2321729495u}, {130, 2470196119u},
    {131, 1510403310u}, {132, 2330923800u}, {133, 2451285445u}, {134, 1758862945u}, {135, 2349158707u},
    {136, 4247579235u}, {137, 3653782520u}, {138, 3321613302u},
};
static void memories_named(void) {
    if (!memories_on()) return;
    char s[48];
    for (int n = 126; n <= 138; n++) {
        snprintf(s, sizeof s, "IsPlayed_Demo%d_0", n), named_add(s, 0, UINT64_MAX);
        snprintf(s, sizeof s, "Demo%d_0", n), named_add(s, 0, UINT64_MAX);
    }
    static const char *const more[] = {"IsPlayed_Demo309_0", "IsPlayed_Demo309_1", "IsRepair_MemoryPhoto_013"};
    for (size_t i = 0; i < sizeof more / sizeof *more; i++) named_add(more[i], 0, UINT64_MAX);
}
// "Talk_Demo<NNN>_0" -> NNN (126..138), else 0.
static int memory_entry_demo(const char *entry) {
    int n = 0;
    char tail = 0;
    if (strncmp(entry, "Talk_Demo", 9) || strlen(entry) != 14 || sscanf(entry + 9, "%3d_%c", &n, &tail) != 2 ||
        tail != '0' || n < 126 || n > 138)
        return 0;
    return n;
}

// coop_story.inc: 0 not a castle / memories event (the usual rules), 1 shared (started for the partner too), 2 own-only
// (the reference waited for it; here as 3), 3 solo (each player's own: not sent, not started for the partner).
static int castle_story_class(const char *flow, const char *entry) {
    if (castle_on()) {
        if (!strcmp(flow, "HyruleCastle"))
            return !strcmp(entry, "BossRoom0") || !strcmp(entry, "GanonDead") || !strcmp(entry, "BeastGanonDead") ? 1 : 0;
        if (!strncmp(flow, "Demo146_", 8) || !strncmp(flow, "Demo139_0", 9)) return 3;  // (the horse's / the memories' own scenes)
        static const char *const own[] = {"Demo141_", "Demo142_", "Demo143_", "Demo145_", "Demo147_", "Demo148_", "Demo720_"};
        for (size_t i = 0; i < sizeof own / sizeof *own; i++)
            if (!strncmp(flow, own[i], strlen(own[i]))) return 2;
    }
    if (memories_on()) {
        if (!strcmp(flow, "RememberTag")) {
            int n = memory_entry_demo(entry);
            if (!n) return 3;
            char f[32];
            snprintf(f, sizeof f, "IsPlayed_Demo%d_0", n);
            return gdt_get_bool(f) == 1 ? 3 : 1;  // (already found here: a second run would count it twice)
        }
        if (!strcmp(flow, "Demo309_2")) {  // its memory entries Demo<NNN>_309 (HerosMemory* stay as before)
            int n = 0;
            return sscanf(entry, "Demo%d_309", &n) == 1 && n >= 126 && n <= 138 ? 3 : 0;
        }
        if (!strncmp(flow, "Demo309_1", 9)) return 3;
        int n = 0;
        char tail = 0;
        if (strlen(flow) == 9 && sscanf(flow, "Demo%3d_%c", &n, &tail) == 2 && tail == '0' && n >= 126 && n <= 138)
            return 3;  // (the movies)
    }
    return 0;
}
// How far the partner's cutscene is still ours to start: def, or more for the castle's three entries.
static float castle_story_range(const char *flow, const char *entry, float def) {
    if (!castle_on() || strcmp(flow, "HyruleCastle")) return def;
    return !strcmp(entry, "BossRoom0") ? 400.0f : !strcmp(entry, "GanonDead") ? 300.0f
           : !strcmp(entry, "BeastGanonDead") ? 1500.0f : def;
}

// The actor to start the partner's memory event with: our copy of the same RememberTag (the flow's "Starter" is the tag in
// the original), else def (our Link). SAVAGEWIND_COOP_MEMORYTAG=0: always def. Unknown whether the event manager appends
// the tag's unique name again to a named start: the caller retries from our Link when a start with the tag fails.
static uint32_t castle_tag_want;
static uint64_t castle_tag_found;
static Cpu *castle_c;  // for the scan's callback
static int castle_tag_filter(const char *n) { return !strcmp(n, "RememberTag") ? 0 : -1; }
static void castle_tag_seen(uint64_t a, const char *n) {
    (void)n;
    if (!castle_tag_found && in_window(a) && in_window(a + 0x600) && castle_tag_want &&
        actor_hash(castle_c, a) == castle_tag_want)
        castle_tag_found = a;
}
static uint64_t memories_actor(Cpu *c, const char *flow, const char *entry, uint64_t def) {
    static int tag = -1;
    if (!memories_on() || !cop_on("SAVAGEWIND_COOP_MEMORYTAG", &tag) || strcmp(flow, "RememberTag")) return def;
    int n = memory_entry_demo(entry);
    uint64_t pi = story_pinfo();
    for (size_t i = 0; n && pi && i < sizeof memory_tags / sizeof *memory_tags; i++) {
        if (memory_tags[i].demo != n) continue;
        castle_tag_want = memory_tags[i].hashid, castle_tag_found = 0;
        castle_c = c;
        walk_actors(c, LD64(pi + PINFO_PLAYER), castle_tag_filter, castle_tag_seen);
        uint64_t hit = castle_tag_found;
        castle_tag_want = 0;
        static int logged;  // (once per memory: a failed start is retried every frame)
        if (logged != n * 2 + (hit != 0))
            LOG("[coop] memories: Talk_Demo%d_0 starts from %s\n", n, hit ? "our copy of the tag" : "our Link (tag not loaded)");
        logged = n * 2 + (hit != 0);
        return hit ? hit : def;
    }
    return def;
}

// ---- a boss-death entry the partner ran while we could not start it
static struct { char entry[24]; uint64_t at, since; int tries; uint32_t loads; } castle_owed;
// (story_frame, where a cutscene of the other player is refused: `why` is its reason)
static void castle_missed(const char *flow, const char *entry, const char *why) {
    if (!castle_on() || strcmp(flow, "HyruleCastle")) return;
    if (strcmp(entry, "GanonDead") && strcmp(entry, "BeastGanonDead")) return;
    // (a player far away when it happened did not take part: no catch-up, the shared-story rule)
    if (!strcmp(why, "too far") || !strcmp(why, "it ran here already")) return;
    snprintf(castle_owed.entry, sizeof castle_owed.entry, "%s", entry);
    castle_owed.at = castle_owed.since = plat_now_ns(), castle_owed.tries = 0, castle_owed.loads = load_count;
    LOG("[coop] castle: the other player ran %s while we could not (%s): we start it when we are back\n", entry, why);
}
static void castle_catch_up(Cpu *c, uint64_t now) {
    if (!castle_owed.entry[0] || now - castle_owed.at < 3000000000ull) return;
    if (castle_owed.loads != load_count || now - castle_owed.since > 180000000000ull) { castle_owed.entry[0] = 0; return; }
    if (!story_start_on()) { castle_owed.entry[0] = 0; return; }  // (nothing starts an event here without STORY_START)
    // done by our own game meanwhile? (GanonDead sets up the Dark Beast; BeastGanonDead ends Ganon)
    bool ganon = !strcmp(castle_owed.entry, "GanonDead");
    if ((ganon && (gdt_get_bool("IsPlayed_Demo145_0") > 0 || gdt_get_bool("LastBossGanonBeastGenerateFlag") > 0)) ||
        (!ganon && gdt_get_bool("IsGanonLiving") == 0)) {
        LOG("[coop] castle: %s happened here by itself\n", castle_owed.entry);
        castle_owed.entry[0] = 0;
        return;
    }
    if (story_event_ptr() || share_paused()) return;  // (an event runs: the death scene, the reload's arrival scene...)
    castle_owed.at = now;                              // (next try in 3 s)
    uint64_t pi = story_pinfo(), pa = pi ? LD64(pi + PINFO_PLAYER) : 0;
    if (!in_window(pa)) return;
    bool ok = story_event_start(c, pa, "HyruleCastle", castle_owed.entry);
    LOG("[coop] castle: catching up on the other player's %s: %s\n", castle_owed.entry, ok ? "started" : "refused");
    if (ok || ++castle_owed.tries >= 5) castle_owed.entry[0] = 0;
}

// Logs the castle's progress flags when they change (a play test reads these lines): only near the castle.
static void castle_watch(uint64_t now, const float p[3]) {
    static uint64_t next;
    if (now < next) return;
    next = now + 1000000000ull;
    if (!castle_zone(p)) return;
    static const char *const watch[] = {
        "FirstInHyruleCastleBossRoom", "IsHyruleCastlePGanonWindDead", "IsHyruleCastlePGanonWaterDead",
        "IsHyruleCastlePGanonFireDead", "IsHyruleCastlePGanonElectricDead", "LastBossIncompleteGanonGenerateFlag",
        "IsPlayed_Demo145_0", "LastBossGanonBeastGenerateFlag", "IsPlayed_Demo147_0", "IsGanonLiving", "GameClear",
    };
    static signed char was[sizeof watch / sizeof *watch];
    static bool init;
    for (size_t i = 0; i < sizeof watch / sizeof *watch; i++) {
        int v = gdt_get_bool(watch[i]);
        if (init && v != was[i]) LOG("[coop] castle: %s %d -> %d\n", watch[i], was[i], v);
        was[i] = (signed char)v;
    }
    if (!init) {
        init = true;
        LOG("[coop] castle: start FirstIn %d Ganon %d BeastGen %d Living %d GameClear %d\n", was[0], was[5], was[7],
            was[9], was[10]);
    }
}
// Once a second, in MainField: the remaining-memories count follows the photo memories found (a flag taken from the
// partner), and the memory flags' changes are logged.
static void memories_frame(Cpu *c, uint64_t now) {
    static uint64_t next;
    if (now < next) return;
    next = now + 1000000000ull;
    static signed char was[14];
    static int32_t was_spot = -999;
    static int stable_want = -1;
    int found = 0;
    for (int n = 126; n <= 138; n++) {
        char f[32];
        snprintf(f, sizeof f, "IsPlayed_Demo%d_0", n);
        int v = gdt_get_bool(f);
        if (v < 0) return;  // (no game data yet)
        if (was[n - 126] != 0 && v != was[n - 126] - 1) LOG("[coop] memories: %s %d -> %d\n", f, was[n - 126] - 1, v);
        was[n - 126] = (signed char)(v + 1);
        if (v == 1 && n <= 137) found++;
    }
    int32_t spot;
    if (!gdt_get_s32("PictureMemory_Spot_Int", &spot)) return;
    if (spot != was_spot) {
        if (was_spot != -999) LOG("[coop] memories: PictureMemory_Spot_Int %d -> %d (%d found)\n", was_spot, spot, found);
        was_spot = spot;
    }
    int want = 12 - found;
    if (story_event_ptr() || spot <= want || spot > 12) { stable_want = -1; return; }
    if (stable_want != want) { stable_want = want; return; }  // (seen once: act on the next reading)
    stable_want = -1;
    if (gdt_set_s32(c, "PictureMemory_Spot_Int", want)) {
        LOG("[coop] memories: PictureMemory_Spot_Int %d -> %d (a memory taken from the other player)\n", spot, want);
        was_spot = want;
    }
    if (want <= 11 && gdt_get_bool("PictureMemory_First1") == 0) gdt_set_bool(c, "PictureMemory_First1", true);
    if (want == 0 && gdt_get_bool("PictureMemory_Find11") == 0) gdt_set_bool(c, "PictureMemory_Find11", true);
}

// Once per game frame (net_frame, after story_frame_all)
static void castle_frame_all(Cpu *c, const float me[3]) {
    if (!castle_on() && !memories_on()) return;
    if (!story_world()) return;
    uint64_t now = plat_now_ns();
    uint32_t here;
    if (!cop_gate(now, &here)) return;
    if (strcmp(cop_g.text, "MainField")) return;  // (all of it happens in the overworld)
    if (castle_on()) castle_catch_up(c, now), castle_watch(now, me);
    if (memories_on()) memories_frame(c, now);
}
static void castle_reset(void) {
    memset(&castle_owed, 0, sizeof castle_owed);
}
