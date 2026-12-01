// Part of runtime/coop.c (included there after coop_pvp.inc, same translation unit): the enemies the game makes at run time
// (no map HashId: a slime that rises out of the ground, a Keese swarm) are the same enemy for every player.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind
// Recomp contributors): runtime/coop/enemies.inc (spawned_on, spawndedup_on, spawned_seen, the spawned / native fields) and
// runtime/coop/enemies_frame.inc (spawn_native_here, spawned_frame with SPAWNDEDUP and KEESEHOST, the rules of enemies_frame
// for run-time enemies). Not ported: wild run-time animals (SPAWNANIMALS, wildlife_guest_population): see "Animals" below.
//
// The problem: a Chuchu made by the game around each player is made by each phone's own spawner, so every phone had its own
// slime and it attacked its own Link. Now the side whose game made one ("native") gives it a co-op id (coop_net_id_tag |
// counter: bit 31 set, bit 30 the host's, else the guest's id in bits 26..28) and always runs it (AI, hits); every other
// side makes a copy by name where the native is, which follows its position and AS with its AI off (coop_enemies.inc
// enemy_follow: the job-delegate swap, or the actor matrix for a body-less enemy), takes the damage totals both ways (a
// kill by either player is a kill everywhere) and is removed when the native side stops reporting it loaded. Our own enemy
// entries carry COOP_ENEMY_SPAWNED, their names go out two per packet (coop_net_set_spawn_names), and the host relays a guest's
// run-time enemies to the other guests (coop_net.c, up to 4 players).
//
// Which kinds (spawned_kind_ok): Enemy_Chuchu_* and Enemy_Keese*, the two the game's ecosystem makes at run time around the
// player. The reference accepts every "Enemy_*" actor without a map hash, but its own comment says "a zero map hash alone
// also matches scripted spawns": a quest or boss enemy made by script (Yiga ambushes Enemy_Assassin_*, Guardian scouts, the
// event Lynel / Hinox / Wizzrobe, the Calamity's minions, a Moblin camp made by a flag) must never be duplicated or deleted,
// and a copy made from a peer's report must not be a name the peer invented. Stal (Enemy_*_Bone_*) stays out (a body falls
// apart and gets up while its head lives: coop_enemies.inc enemy_want), so do the dragons. Wandering Bokoblins / Lizalfos at
// night are not known to be run-time (they were placed ones, with a map HashId, in every log of this port). More kinds for a
// test: SAVAGEWIND_COOP_SPAWNED_KINDS="Enemy_Lizalfos_,Enemy_Octarock" (prefixes, each starting with "Enemy_"; Stal / dragons
// refused). The attach line logs `pool=1` when the actor is in the game's placement pool (fauna_ecosystem: the same record
// list that tells an ecosystem animal from a scripted one); SAVAGEWIND_COOP_SPAWNED_POOL=1 makes that a requirement.
//
// Both games make random spawns of their own, near their own player: SPAWNDEDUP (default on): a guest that is told of the
// host's run-time enemy and has one of the same kind within SPAWN_DEDUP_R of it, untouched by both players, removes its own
// and shows the host's copy; the host waits SPAWN_DEDUP_GRACE before copying a guest spawn that has a twin of its own, so the
// guest has had time to remove it. KEESEHOST (default on): a guest with the host within KEESE_HOST_R removes its own untouched
// Keese at once (the swarms are made at other places than the host's): only the host's fly for both. With more than two
// players the dedup removes a guest's twin of the HOST's enemy only (two guests removing each other's would leave none): a
// spawn of two guests is shown twice, as is every spawn when SAVAGEWIND_COOP_SPAWNDEDUP=0.
//
// Never a loop of copies copying each other: an actor is looked at only if the table does not know it and it is not one we
// made or removed (a ring of {actor, unit id} that outlives the table entry: a deleted actor can stay in the world list for
// a few frames). Never created during a load, an event, a menu, with our Link dead (revive_holding) or before the world has
// been up for a while (sp_hold); one creation per spawn_turn (the 4 ms budget), at most SPAWN_PER_TICK a tick and SPAWN_COPIES
// alive. A load or an area change forgets every run-time entry and the ring (nothing is deleted: the world is gone with the
// actors, coop_enemies.inc enemies_release_all -> spawned_released). If we stop sharing the world with the host (a guest whose
// partner is another guest) the copies are deleted (spawned_drop_copies).
//
// Animals: the reference shares the wild run-time animals the same way (Animal_* with kinds in animal_name, SPAWNANIMALS, plus
// "wildlife_guest_population": the guest removes the ecosystem foxes / deer / boars within 85 m of the host). Here
// coop_fauna.inc has the small ones. For mammals this would need: animal kinds in the allow-list (and in coop_net.c's
// spawn_name_ok, which accepts "Animal_" already), the Enemy table taking an `animal` flag (no target steering, no wake kick, no
// look-at, the packet slots after the enemies: coop_npc.inc's budget), the ecosystem rule (fauna_ecosystem: pool membership,
// otherwise a quest animal or a horse would be copied) and the host-radius population stop; not done, it is a different risk.
//
// Switches: SAVAGEWIND_COOP_SPAWNED=0 (off: each game's own run-time enemies, as before), SAVAGEWIND_COOP_SPAWNDEDUP=0,
// SAVAGEWIND_COOP_KEESEHOST=0 (as in the reference), SAVAGEWIND_COOP_SPAWNED_KINDS, SAVAGEWIND_COOP_SPAWNED_POOL=1.
// Integration (see the report): the #include in coop.c; the rest is in coop_enemies.inc (enemy_seen, enemy_entry, the frame).
#define SPAWN_NEAR 100.0f                   // a copy is made for a native within this of our player
#define SPAWN_DEDUP_R 30.0f                 // same kind this close = the same random spawn
#define SPAWN_DEDUP_GRACE 5000000000ull     // host: wait this long before copying a guest spawn with a twin here
#define SPAWN_DEDUP_SETTLE 3000000000ull    // host: ... and this long before copying any guest spawn
#define KEESE_HOST_R 60.0f                  // guest: the host this close makes the Keese for both
#define SPAWN_NATIVES 40                    // run-time enemies of ours tracked at once
#define SPAWN_COPIES 16                     // copies alive at once
#define SPAWN_PER_TICK 2                    // creations per half second
#define SPAWN_RING 64
#define SPAWN_TWINS 128

static bool spawned_on(void) {
    static int on = -1;
    if (on < 0) on = share_sw("SAVAGEWIND_COOP_SPAWNED");
    return on;
}
static bool spawndedup_on(void) {
    static int on = -1;
    if (on < 0) on = share_sw("SAVAGEWIND_COOP_SPAWNDEDUP");
    return on;
}
static bool keesehost_on(void) {
    static int on = -1;
    if (on < 0) on = share_sw("SAVAGEWIND_COOP_KEESEHOST");
    return on;
}
static bool spawned_pool_required(void) {
    static int on = -1;
    if (on < 0) on = getenv("SAVAGEWIND_COOP_SPAWNED_POOL") && !strcmp(getenv("SAVAGEWIND_COOP_SPAWNED_POOL"), "1");
    return on;
}

// The allow-list: the random-spawn kinds. Applied to our own actors and to every name heard from the network.
static bool spawned_kind_ok(const char *name) {
    static const char *const kinds[] = {"Enemy_Chuchu_", "Enemy_Keese"};
    static char extra[8][40];
    static int extra_n = -1;
    if (extra_n < 0) {  // (SAVAGEWIND_COOP_SPAWNED_KINDS, once)
        extra_n = 0;
        const char *s = getenv("SAVAGEWIND_COOP_SPAWNED_KINDS");
        while (s && *s && extra_n < 8) {
            size_t n = strcspn(s, ", ");
            if (n >= 8 && n < sizeof extra[0] && !strncmp(s, "Enemy_", 6)) {
                memcpy(extra[extra_n], s, n), extra[extra_n][n] = 0;
                extra_n++;
            }
            s += n;
            while (*s == ',' || *s == ' ') s++;
        }
    }
    if (strncmp(name, "Enemy_", 6) || strstr(name, "_Bone") || !strncmp(name, "Enemy_Dragon", 12)) return false;
    for (size_t i = 0; i < sizeof kinds / sizeof kinds[0]; i++)
        if (!strncmp(name, kinds[i], strlen(kinds[i]))) return true;
    for (int i = 0; i < extra_n; i++)
        if (!strncmp(name, extra[i], strlen(extra[i]))) return true;
    return false;
}

// ---- what we made or removed: {actor, unit id} of the copies we created and of the natives we deleted. Such an actor is
// never attached (as a native it would be copied back by the other side: a loop of copies)
static struct { uint64_t actor; uint32_t id; } sp_ring[SPAWN_RING];
static int sp_ring_w;
static uint32_t sp_counter;
static void sp_ring_add(uint64_t a) {
    if (!in_window(a)) return;
    sp_ring[sp_ring_w % SPAWN_RING].actor = a, sp_ring[sp_ring_w % SPAWN_RING].id = LD32(a + PROC_ID);
    sp_ring_w++;
}
static bool sp_ring_has(uint64_t a) {
    for (int i = 0; i < SPAWN_RING; i++)
        if (sp_ring[i].actor == a && in_window(a) && LD32(a + PROC_ID) == sp_ring[i].id) return true;
    return false;
}
// The scan's question: do we know this actor (a native or a copy in the table, or one of the ring)?
static bool spawned_known(uint64_t a) {
    if (sp_ring_has(a)) return true;
    for (int i = 0; i < enemy_count; i++)
        if (enemies[i].spawned && enemies[i].actor == a && enemy_alive(&enemies[i])) return true;
    return false;
}

static int sp_count(bool native) {
    int n = 0;
    for (int i = 0; i < enemy_count; i++)
        if (enemies[i].spawned && enemies[i].native == native && enemies[i].actor) n++;
    return n;
}

// The game made an enemy of this kind without a map hash: ours, from now on (scan callback, enemy_seen)
static void spawned_seen(uint64_t a, const char *name, int32_t life) {
    if (!spawned_on() || !spawned_kind_ok(name) || sp_ring_has(a)) return;
    for (int i = 0; i < enemy_count; i++)
        if (enemies[i].actor == a) return;  // (known: one of ours, or a copy we made)
    // (an id needs to say whose it is: a guest not told its own id yet waits; nobody to share with: nothing to track)
    if ((!coop_net_is_host() && coop_net_my_id() <= 0) || !coop_net_players(5.0)) return;
    if (sp_count(true) >= SPAWN_NATIVES) return;
    bool pool = fauna_ecosystem(a);
    if (spawned_pool_required() && !pool) return;
    uint32_t id = 0x80000000u | coop_net_id_tag() | (++sp_counter & 0x03ffffffu);
    int k = enemy_slot(id, name);
    if (k < 0) return;
    Enemy *e = &enemies[k];
    e->spawned = e->native = e->mine = true;
    e->actor = a, e->unit = LD64(a + PROC_UNIT), e->unit_id = LD32(a + PROC_ID), e->vtable = LD64(a);
    e->seen_ns = e->born_ns = plat_now_ns();
    e->base = e->last = life;
    LOG("[coop] run-time enemy %s attached as %08x: life %d, pool=%d, mapobj %llx\n", e->name, id, life, pool,
        (unsigned long long)LD64(a + ACTOR_MAPOBJ));
}

// A load, an area change, the title screen: the world's actors are gone; ours and the copies are forgotten (not deleted)
static void spawned_released(void) {
    for (int i = 0; i < enemy_count; i++) {
        Enemy *e = &enemies[i];
        if (!e->spawned) continue;
        e->actor = 0, e->following = false, e->nslots = 0;
        if (e->native) e->own = 0, e->hurt_ns = 0;  // (it is gone: no totals to send, the other side's copy goes away)
    }
    memset(sp_ring, 0, sizeof sp_ring);
    sp_ring_w = 0;
}

// Copies are deleted (the world is still there): follow state undone first, then the game's own delete
static void sp_delete(Cpu *c, Enemy *e) {
    if (e->following) follow_end(e);
    despawn_now(c, e->actor);
    sp_ring_add(e->actor);
    e->actor = 0, e->following = false, e->nslots = 0, e->mtx_follow = false;
}
static void spawned_drop_copies(Cpu *c) {
    for (int i = 0; i < enemy_count; i++) {
        Enemy *e = &enemies[i];
        if (e->spawned && !e->native && e->actor && enemy_alive(e)) sp_delete(c, e);
    }
}

// Run-time enemies must not be made while the game is busy with something else
static bool sp_hold(void) { return load_on || revive_holding() || framepace_in_event() || share_paused() || !share_in_world(); }

// Is the player whose run-time enemy `id` is (the id names it; the partner when it names nobody) in our world and area?
static bool sp_native_here(uint32_t id) {
    int pid = coop_net_id_origin(id);
    bool other = pid >= 0 && pid != coop_net_partner_id() && pid != coop_net_my_id();
    if (other) coop_net_view(pid);
    CoopState rs;
    double rage = 99;
    bool here = coop_net_get_remote(&rs, &rage) && rage < 1.0 && (rs.flags & COOP_FLAG_IN_WORLD) && rs.area == enemy_area;
    coop_net_view(-1);
    return here;
}

// Twice a second (called from enemies_frame, after the scan): our names out; our twins removed (guest); copies of the
// others' enemies removed or made.
typedef struct { uint32_t id; uint64_t ns; } SpawnTwin;
static void spawned_frame(Cpu *c, uint64_t now, const float me[3]) {
    static uint64_t next_ns;
    static int name_turn;
    if (!spawned_on() || now < next_ns || load_on) return;
    next_ns = now + 500000000ull;
    bool hold = sp_hold();
    bool host = coop_net_is_host();
    // Is another player with us? (a guest: the host, its world partner; the host: any guest that shares the world)
    CoopState rs = {0};
    double rage = 99;
    bool peer_here;
    if (host) {
        peer_here = (coop_net_world_players(1.0) & ~1u) != 0;
    } else {
        peer_here = coop_net_get_remote(&rs, &rage) && rage < 1.0 && (rs.flags & COOP_FLAG_IN_WORLD) && rs.area == enemy_area;
    }
    // Our natives' names, COOP_SPAWN_NAMES per packet, in turns
    CoopSpawnName names[COOP_SPAWN_NAMES];
    int nn = 0, natives = sp_count(true);
    for (int i = 0, j = 0; i < enemy_count && nn < COOP_SPAWN_NAMES; i++) {
        const Enemy *e = &enemies[i];
        if (!(e->spawned && e->native && e->actor)) continue;
        int turn = j++;
        if (natives > COOP_SPAWN_NAMES && (turn - name_turn + natives) % natives >= COOP_SPAWN_NAMES) continue;
        names[nn] = (CoopSpawnName){.id = e->hash};
        snprintf(names[nn].name, sizeof names[nn].name, "%s", e->name);
        nn++;
    }
    name_turn = natives ? (name_turn + COOP_SPAWN_NAMES) % natives : 0;
    coop_net_set_spawn_names(names, nn);

    static CoopEnemyDamage rem[64];
    static double heard[64];
    int n = coop_net_remote_spawned(rem, heard, 64);
    static SpawnTwin twin[SPAWN_TWINS];  // guest: host ids that replaced one of ours; host: when a guest spawn was first heard
    static int twin_n, twin_w;
    bool dedup = spawndedup_on() && peer_here;
    // Guest: each run-time enemy of the HOST's replaces at most one of our own of the same kind within SPAWN_DEDUP_R of it
    // that neither player has hurt: ours is deleted (its entry then goes out without LOADED: the host removes its copy), and
    // the host's copy is made below as usual.
    if (dedup && !host) {
        for (int i = 0; i < n; i++) {
            const CoopEnemyDamage *r = &rem[i];
            if (heard[i] >= 3.0 || !(r->flags & COOP_ENEMY_LOADED) || coop_net_id_origin(r->hash) != 0) continue;
            bool used = false;
            for (int t = 0; t < twin_n && !used; t++) used = twin[t].id == r->hash;
            if (used) continue;
            float p[3], rot[4];
            double age = 99;
            char name[COOP_SPAWN_NAME_LEN];
            if (!coop_net_remote_enemy_pos(r->hash, p, rot, &age, NULL, 0) || age >= ENEMY_FOLLOW_MAX_AGE ||
                !coop_net_remote_spawn_name(r->hash, name, sizeof name) || !spawned_kind_ok(name))
                continue;
            int best = -1;
            float bd = SPAWN_DEDUP_R;
            for (int k = 0; k < enemy_count; k++) {
                Enemy *o = &enemies[k];
                if (!(o->spawned && o->native && o->actor) || strcmp(o->name, name) || o->own ||
                    coop_net_remote_damage(o->hash) || !enemy_alive(o))
                    continue;
                float q[3], d = enemy_dist(o->actor, p, q);
                if (d < bd) bd = d, best = k;
            }
            if (best < 0) continue;
            Enemy *o = &enemies[best];
            LOG("[coop] run-time enemy %s %08x: ours, %.1f m from the host's %08x, removed (the host's is shown)\n", o->name,
                o->hash, bd, r->hash);
            sp_delete(c, o);
            twin[twin_w++ % SPAWN_TWINS] = (SpawnTwin){r->hash, now};  // (a ring: the oldest is overwritten)
            if (twin_n < SPAWN_TWINS) twin_n++;
        }
    }
    // KEESEHOST: Keese swarms are made by each game's own spawner around its own player, at other places than the host's
    // (> SPAWN_DEDUP_R), so the twin rule rarely matches. A guest with the host within KEESE_HOST_R removes its own untouched
    // Keese at once (before the host's 3 s wait copies them): only the host's swarms fly for both.
    if (peer_here && !host && keesehost_on()) {
        float dx = rs.pos[0] - me[0], dy = rs.pos[1] - me[1], dz = rs.pos[2] - me[2];
        if (dx * dx + dy * dy + dz * dz < KEESE_HOST_R * KEESE_HOST_R)
            for (int k = 0; k < enemy_count; k++) {
                Enemy *o = &enemies[k];
                if (!(o->spawned && o->native && o->actor) || strncmp(o->name, "Enemy_Keese", 11) || o->own ||
                    coop_net_remote_damage(o->hash) || !enemy_alive(o))
                    continue;
                LOG("[coop] run-time enemy %s %08x: ours, the host is near: removed (the host's swarms are shown)\n", o->name,
                    o->hash);
                sp_delete(c, o);
            }
    }
    // Our copies whose native the other side no longer reports loaded (or at all for 3 s), or that are far: removed
    for (int i = 0; i < enemy_count; i++) {
        Enemy *e = &enemies[i];
        if (!e->spawned || e->native || !e->actor || !enemy_alive(e)) continue;
        uint32_t fl = 0;
        double fage = 99;
        bool there = sp_native_here(e->hash) && coop_net_remote_enemy_flags(e->hash, &fl, &fage) && fage < 3.0 &&
                     (fl & COOP_ENEMY_LOADED);
        float q[3];
        int32_t life = (int32_t)LD32(e->actor + ENEMY_LIFE);
        if (life > 0 && (!there || enemy_dist(e->actor, me, q) > SPAWN_NEAR + 40.0f)) {
            LOG("[coop] run-time enemy %s %08x: copy removed (%s)\n", e->name, e->hash,
                there ? "far away" : "the other side no longer has it");
            sp_delete(c, e);
            e->retry_ns = now + 2000000000ull;
        }
    }
    // Copies of the others' run-time enemies
    int made = 0, copies = sp_count(false);
    for (int i = 0; i < n; i++) {
        const CoopEnemyDamage *r = &rem[i];
        int k = 0;
        while (k < enemy_count && enemies[k].hash != r->hash) k++;
        Enemy *e = k < enemy_count ? &enemies[k] : NULL;
        // (ids carry the side that made them; a copy exists; a placed enemy whose HashId looks like an id is not ours to copy)
        if (e && (!e->spawned || e->native || (e->actor && enemy_alive(e)))) continue;
        if (hold || made >= SPAWN_PER_TICK || copies >= SPAWN_COPIES || !spawn_turn()) break;
        float p[3] = {0, 0, 0}, rot[4];
        double age = 99;
        bool fresh = coop_net_remote_enemy_pos(r->hash, p, rot, &age, NULL, 0) && age < ENEMY_FOLLOW_MAX_AGE;
        bool there = heard[i] < 3.0 && (r->flags & COOP_ENEMY_LOADED) && sp_native_here(r->hash);
        float dx = p[0] - me[0], dy = p[1] - me[1], dz = p[2] - me[2];
        bool near = fresh && dx * dx + dy * dy + dz * dz < SPAWN_NEAR * SPAWN_NEAR;
        if (!there || !near || (e && (e->dead || now < e->retry_ns))) continue;
        char name[COOP_SPAWN_NAME_LEN];
        if (!coop_net_remote_spawn_name(r->hash, name, sizeof name)) continue;  // (comes with a later packet)
        if (!spawned_kind_ok(name)) continue;
        if (dedup && host) {  // a guest's spawn with a twin of ours: the guest gets time to remove its own
            int t = 0;
            while (t < twin_n && twin[t].id != r->hash) t++;
            if (t == twin_n) {
                t = twin_w++ % SPAWN_TWINS;
                twin[t] = (SpawnTwin){r->hash, now};
                if (twin_n < SPAWN_TWINS) twin_n++;
            }
            bool has_twin = false;
            for (int k2 = 0; k2 < enemy_count && !has_twin; k2++) {
                const Enemy *o = &enemies[k2];
                float q[3];
                has_twin = o->spawned && o->native && o->actor && !strcmp(o->name, name) && enemy_dist(o->actor, p, q) < SPAWN_DEDUP_R;
            }
            // (our scan runs every 2 s: the guest's spawn may arrive before our own twin is attached: every guest spawn
            // waits SPAWN_DEDUP_SETTLE first, the reference's probe run 2)
            if (now - twin[t].ns < SPAWN_DEDUP_SETTLE) continue;
            if (has_twin && now - twin[t].ns < SPAWN_DEDUP_GRACE) continue;
            if (has_twin && now - twin[t].ns < SPAWN_DEDUP_GRACE + 600000000ull)
                LOG("[coop] run-time enemy %s %08x: the guest kept its own next to ours: copied\n", name, r->hash);
        }
        if (!e) {  // (a table place first: no creation that would have to be undone)
            k = enemy_slot(r->hash, name);
            if (k < 0) continue;
            e = &enemies[k];
            e->spawned = true;
        }
        uint32_t pfl = 0;
        double pfage = 99;
        coop_net_remote_enemy_flags(r->hash, &pfl, &pfage);
        // (the position is the body's, ~1 m above the feet; with MTXPOS it is the feet)
        float at[3] = {p[0], p[1] - ((pfl & COOP_ENEMY_MTXPOS) ? 0.0f : 1.0f), p[2]};
        uint64_t a = spawn_now(c, name, at);
        made++;
        if (!a) {
            e->retry_ns = now + 5000000000ull;
            LOG("[coop] run-time enemy %s %08x: the game did not create a copy\n", name, r->hash);
            continue;
        }
        sp_ring_add(a);  // (ours: never a native)
        copies++;
        e->actor = a, e->unit = LD64(a + PROC_UNIT), e->unit_id = LD32(a + PROC_ID), e->vtable = LD64(a);
        e->following = false, e->seen_ns = e->born_ns = now, e->playing[0] = 0, e->body = 0, e->nowrap_ns = 0;
        e->nslots = 0, e->unfreeze = 0, e->mtx_follow = e->mtx_awake = false, e->mtx_chk_ns = 0;
        e->pend = 0, e->inject_ns = 0, e->rec_kept = false, e->remote_known = false, e->mine = false;
        int32_t life = (int32_t)LD32(a + ENEMY_LIFE);
        if (life > e->base && life <= 100000) e->base = life;
        e->last = life;
        LOG("[coop] run-time enemy %s %08x: copy created at %.1f %.1f %.1f (life %d, their damage %u)\n", name, r->hash, at[0],
            at[1], at[2], life, coop_net_remote_damage(r->hash));
    }
}
