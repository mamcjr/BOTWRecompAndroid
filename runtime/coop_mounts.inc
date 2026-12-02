// Part of runtime/coop.c (included there after coop_horse.inc and coop_avatar.inc, same translation unit; uses coop_horse.inc's
// puppet helpers horse_puppet / horse_pup_need / horse_write_inputs / horse_orthonormal and its horse_tx, and the avatar's
// bone-modifier helpers avx_node_link / avx_node_unlink / avx_rot_about): the mounts that are not horses. Ported from
// SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind Recomp
// contributors): the "other mounts" of runtime/coop/horse.inc (mount_kind, mount_riding_kind, the AS tables, the finding, the
// rider's seat, the twin check) and runtime/coop/cyclefx.inc.
//
// Kinds (the same CoopHorse of the state packet carries them; the receiver tells the kind from the body name):
//   MOUNT_SEAL   a sand seal (Animal_Sunazarashi*) while the player surfs behind it (AS WakeBoard*): the puppet runs in front of
//                the figure, which stays where its own state puts it (on the rope).
//   MOUNT_SIDON  Prince Sidon (Npc_ZoraB001) while the player rides on his back (AS Rideon*Zora, *ZoraRide).
//   MOUNT_CYCLE  the Master Cycle (GameROMMotorcycle) while the AS is Motorcycle*: its wheels roll and the handlebar steers
//                (cyclefx.inc: the puppet has no driving AS, so bone-modifier nodes of our own turn Wheel_F, Wheel_R and Handle).
//   MOUNT_WILD   a wild deer / doe / bear the player jumped on (the rider AS is a horse's; no GameRomHorse near).
// Sender (mounts_publish, net_frame after horse_publish, every frame): while our Link rides one of those (slot-0 AS) the
// nearest body of the kind within mount_find_m is tracked and, as for a horse, the state packet gets a CoopHorse (name, matrix,
// velocity, the AS of its first COOP_HORSE_SLOTS slots as an index into that kind's table below, its input values, the rider
// relative to its matrix); it is still sent MOUNT_KEEP_S after the ride. It runs only when horse_publish sent no horse this
// frame (one CoopHorse a player), and only when OUR overlay has the puppet for that actor (the other phone has the same one).
// Receiver (mounts_frame, once per figure, right after horse_frame and before armor_frame): the puppet Dm_CoopH_<actor>
// placed on the sent matrix (smoothed) playing the sent AS with the sent inputs, the figure seated on it when RIDDEN, hidden
// while the same actor stands within MOUNT_TWIN_M in our own world (the animal / NPC sync may show it already).
//
// NEEDS THE OVERLAY (coop_overlay.c does not build these puppets yet: horse_kind() knows only GameRomHorse*): per actor an
// "Dm_CoopH_<actor>" entry in coop_horse.txt: a physics-free NPC puppet (AI DemoDummy, like the horse ones of
// make_horse_pack) with the real actor's MODEL (bfres / unit of the actor's own ModelList: Motorcycle.sbfres for
// GameROMMotorcycle, the seal's, Sidon's, the deer's / doe's / bear's) and that actor's own AS list and AS files (the names of
// the tables below; the cycle's list is only Close / MatAnim / Open / PreCooking*, it has no driving AS). Actor names
// (<= 23 characters: coop_net.h CoopHorse.body): GameROMMotorcycle, Animal_Sunazarashi (the Gerudo seal: the name the
// base game's actor has, with its suffix if any: a name matched by prefix), Npc_ZoraB001, Animal_Deer_A / Animal_Doe_A /
// Animal_Bear_A (+ the variants the game has). Without them nothing is sent and nothing shows (one log line per name).
//
// Not ported: the dev commands (`coop mount track`, `coop cycle fake / report`), the cycle's suspension travel and real wheel
// spin when skidding, the AS restart by time object (a new AS instance on the layer is the only restart sign, as horse_publish).
// Rules: nothing is sent, applied or touched while a save loads (load_on) or before the world has been up for SHARE_SETTLE_NS;
// puppets are neither made nor deleted during an event or a menu; a load or an area change drops every pointer; for more than
// two players every other player has its own puppet (mt_rx[FIGURES]). Game code: 1.9.0 only; the bone-modifier calls are
// first-word checked by avx_bmod_ok (the cycle's wheels stay still without them).
// SAVAGEWIND_COOP_MOUNTS=0: off (all of these); SAVAGEWIND_COOP_SEAL / SIDON / CYCLE / MOUNTWILD=0: one kind;
// SAVAGEWIND_COOP_CYCLEFX=0: a cycle puppet without turning wheels. SAVAGEWIND_COOP_HORSE=0 also turns all of it off.

enum { MOUNT_HORSE, MOUNT_SEAL, MOUNT_SIDON, MOUNT_CYCLE, MOUNT_WILD, MOUNT_KINDS };
static const char *const mount_kind_name[MOUNT_KINDS] = {"horse", "sand seal", "Sidon", "Master Cycle", "wild animal"};
#define MOUNT_KEEP_S 3.0     // still sent this long after the ride ends (no ghost left behind)
#define MOUNT_KEEP_M 150.0f
#define MOUNT_TWIN_M 4.0f
#define CYC_WHEEL_R 0.45f    // (bphysics: both wheel shapes are spheres of radius 0.45)
#define CYC_WHEELBASE 1.55f
#define CYC_STEER_MAX 0.6f   // radians
#define CYC_BONES 3          // Wheel_F, Wheel_R, Handle

static const char *const mount_seal_as[] = {
    "", "Damage", "Damage_To_Dizzy", "Damage_Village", "Dash", "Dead", "Dizzy", "Dizzy_To_Wait_Ground", "Dizzy_Wall", "Eat",
    "Electric", "Free_Fall", "Hearing", "Hearing_End", "LocationWait", "Look", "Move_Attack_Gear1", "Move_Attack_Gear2",
    "Move_Attack_Gear3", "Move_Attack_Gear4", "Move_Escape_Gear1", "Move_Escape_Gear2", "Move_Escape_Gear3",
    "Move_Escape_Gear4", "Move_Escape_Ground", "Move_Gear1", "Move_Gear2", "Move_Gear3", "Move_Gear4", "Move_Normal_Gear1",
    "Move_Normal_Gear2", "Move_Normal_Gear3", "Move_Normal_Gear4", "Notice", "Return_End", "Return_St", "Search", "Stagger",
    "Swim", "Swim_End", "Swim_Ground", "Swim_St", "To_Swim", "Turn_Attack", "Turn_Escape", "Turn_Notice", "Wait",
    "Wait_Curve_L", "Wait_Curve_R", "Wait_No_Move"};
static const char *const mount_sidon_as[] = {  // (Npc_ZoraB001's body AS; faces, sleep and most talk left out)
    "", "Act_Call_Hello", "Act_Greetings", "Act_LookAround", "Act_LookDown", "Act_Lookfar", "Act_On_Link", "Act_Repair",
    "Act_Sink", "Act_Sink_Ed", "Act_Squat", "Act_Swim_Ejection", "Act_Swim_Hello", "Act_Victory", "Act_Wait",
    "Act_Wander_Wait", "Attack", "Crouch", "Crouch_Ed", "Crouch_To_Stand", "Detect", "DetectTurn", "Down", "Escape",
    "Escape_Sink", "Escape_Sink_Ed", "GetUp", "Guard", "GuardEquip", "GuardHit", "GuardMove", "GuardMoveLoop", "GuardTurn",
    "GuardUnequip", "Hello", "LookAround", "Meeting", "Move_End", "OpenDoor", "Point", "Run", "Run_Rain", "Stagger",
    "Stagger_Upper", "Stagger_Upper_Run", "Surprised", "Swim_Escape", "Swim_Run", "Swim_Walk", "Turn", "Victory", "Wait",
    "Walk", "Talk", "Talk_Wait"};
static const char *const mount_cycle_as[] = {"", "Close", "MatAnim", "Open", "PreCooking", "PreCookingFairy"};
static const char *const mount_wild_as[] = {  // (Animal_Bear_A's list; the deer's and doe's are a subset of it)
    "", "Attack", "Attack_Area", "Attack_Howling", "BackStep", "Courbette", "Courbette_For_Rodeo", "Damage", "Dead", "Dislike",
    "Dislike_For_Charge", "Eat", "Electric", "FallOff", "Free_Fall", "Hearing", "Hearing_End", "Hit_BackStep", "Howling",
    "LocationWait", "Look", "Move_AttackEx_Gear1", "Move_Attack_Gear1", "Move_Attack_Gear2", "Move_Attack_Gear3",
    "Move_Attack_Gear4", "Move_Back", "Move_EscapeEx_Gear1", "Move_Escape_Gear1", "Move_Escape_Gear2", "Move_Escape_Gear3",
    "Move_Escape_Gear4", "Move_Gear1", "Move_Gear2", "Move_Gear3", "Move_Gear4", "Move_Normal_Gear1", "Move_Normal_Gear2",
    "Move_Normal_Gear3", "Move_Normal_Gear4", "Notice", "Roar", "RoarLoop", "Rodeo", "Search", "Slip", "SlipPost",
    "Sprain_Gear1", "Stagger", "Turn_Attack", "Turn_Escape", "Turn_Notice", "Wait", "Wait_Curve_L", "Wait_Curve_R"};
#define MOUNT_TAB(t) (int)(sizeof t / sizeof t[0])
_Static_assert(MOUNT_TAB(mount_seal_as) <= COOP_HORSE_AS_COUNT && MOUNT_TAB(mount_sidon_as) <= COOP_HORSE_AS_COUNT &&
                   MOUNT_TAB(mount_cycle_as) <= COOP_HORSE_AS_COUNT && MOUNT_TAB(mount_wild_as) <= COOP_HORSE_AS_COUNT,
               "mount AS tables fit the horse AS index (protocol)");
static const char *const *mount_as_table(int kind, int *count) {
    switch (kind) {
    case MOUNT_SEAL: *count = MOUNT_TAB(mount_seal_as); return mount_seal_as;
    case MOUNT_SIDON: *count = MOUNT_TAB(mount_sidon_as); return mount_sidon_as;
    case MOUNT_CYCLE: *count = MOUNT_TAB(mount_cycle_as); return mount_cycle_as;
    case MOUNT_WILD: *count = MOUNT_TAB(mount_wild_as); return mount_wild_as;
    default: *count = COOP_HORSE_AS_COUNT; return horse_as_names;
    }
}
// The mount kind of an actor name (-1: not a mount; MOUNT_HORSE for a horse body, which horse_frame shows, not this file).
static int mount_kind(const char *n) {
    if (horse_body_name(n)) return MOUNT_HORSE;
    if (strlen(n) >= 24) return -1;
    if (horse_starts(n, "Animal_Sunazarashi")) return MOUNT_SEAL;
    if (!strcmp(n, "Npc_ZoraB001")) return MOUNT_SIDON;
    if (!strcmp(n, "GameROMMotorcycle")) return MOUNT_CYCLE;
    if (horse_starts(n, "Animal_Deer_") || horse_starts(n, "Animal_Doe_") || horse_starts(n, "Animal_Bear_")) return MOUNT_WILD;
    return -1;
}
static bool mount_kind_on(int kind) {
    static int on[MOUNT_KINDS] = {-1, -1, -1, -1, -1}, all = -1;
    if (kind <= MOUNT_HORSE || kind >= MOUNT_KINDS) return false;
    if (all < 0) {
        all = share_sw("SAVAGEWIND_COOP_MOUNTS");
        LOG("[coop] mounts: the other players' sand seal / Sidon / Master Cycle / wild deer and bears shown (ours sent): %s\n",
            all ? "on" : "off");
    }
    if (on[kind] < 0) {
        static const char *const env[MOUNT_KINDS] = {"", "SAVAGEWIND_COOP_SEAL", "SAVAGEWIND_COOP_SIDON", "SAVAGEWIND_COOP_CYCLE",
                                                     "SAVAGEWIND_COOP_MOUNTWILD"};
        on[kind] = all && share_sw(env[kind]);
    }
    return on[kind];
}
static float mount_find_m(int kind) { return kind == MOUNT_SEAL ? 16.0f : HORSE_FIND_M; }  // (the seal pulls the surfer on a rope)
// Which non-horse mount the player's slot-0 AS says it rides (-1: none). A horse's rider AS stands for a wild animal when no
// horse is being sent (mounts_publish asks horse_tx).
static int mount_riding_kind(const char *as, bool no_horse) {
    if (horse_starts(as, "WakeBoard")) return MOUNT_SEAL;
    if (strstr(as, "ZoraRide") || (horse_starts(as, "Rideon") && strstr(as, "Zora"))) return MOUNT_SIDON;
    if (horse_starts(as, "Motorcycle")) return MOUNT_CYCLE;
    if (no_horse && horse_riding_as(as)) return MOUNT_WILD;
    return -1;
}
static bool mount_cyclefx_on(void) {
    static int on = -1;
    if (on < 0) on = share_sw("SAVAGEWIND_COOP_CYCLEFX");
    return on;
}

// ---- sender
typedef struct {
    Held part;
    int kind;
    bool riding;
    uint64_t ridden_ns, find_ns;
    uint32_t loads, area;
    uint8_t seq[COOP_HORSE_SLOTS], as[COOP_HORSE_SLOTS];
    char as_last[COOP_HORSE_SLOTS][48];
    uint64_t layer_inst[COOP_HORSE_SLOTS][HORSE_LAYERS], inst_last[COOP_HORSE_SLOTS];
    int8_t cur_layer[COOP_HORSE_SLOTS];
    CoopHorse sent;
} MtTx;
static MtTx mt_tx;
static struct { float at[3]; unsigned kinds; Held got; } mt_find;  // (walk_actors passes no context)
static int mt_want(const char *n) {
    int k = mount_kind(n);
    return k > MOUNT_HORSE && (mt_find.kinds >> k & 1) ? 1 : -1;
}
static void mt_seen(uint64_t a, const char *name) {
    float p[3], d = enemy_dist(a, mt_find.at, p);
    if (d >= mt_find.got.best) return;
    Held *h = &mt_find.got;
    h->best = d, h->actor = a, h->unit = LD64(a + PROC_UNIT), h->id = LD32(a + PROC_ID);
    snprintf(h->name, sizeof h->name, "%s", name);
}
static int mt_table_index(const char *const *tab, int n, const char *name) {
    if (!name[0]) return 0;
    for (int i = 1; i < n; i++)
        if (!strcmp(name, tab[i])) return i;
    return 0;
}
static void mt_forget(void) {
    if (mt_tx.part.actor) LOG("[coop] mounts: %s no longer sent\n", mt_tx.part.name);
    uint32_t loads = mt_tx.loads, area = mt_tx.area;
    memset(&mt_tx, 0, sizeof mt_tx);
    mt_tx.loads = loads, mt_tx.area = area;
}

// (net_frame, after horse_publish) sends the non-horse mount our Link rides, or leaves the packet as horse_publish made it
static void mounts_publish(Cpu *c, uint64_t pinfo, uint32_t area) {
    if (!horse_on()) return;
    uint64_t now = plat_now_ns(), pa = LD64(pinfo + PINFO_PLAYER);
    if (load_count != mt_tx.loads) mt_forget(), mt_tx.loads = load_count;
    if (area != mt_tx.area) mt_forget(), mt_tx.area = area;
    if (!in_window(pa) || load_on || !share_in_world()) {
        if (mt_tx.part.actor) mt_forget();
        return;
    }
    bool horse_sent = horse_tx.part[0].actor != 0;
    char as[64];
    enemy_as_name(c, pa, as, sizeof as);
    int rkind = horse_sent ? -1 : mount_riding_kind(as, true);
    if (rkind > MOUNT_HORSE && !mount_kind_on(rkind)) rkind = -1;
    if (horse_sent && mt_tx.part.actor) mt_forget();  // (a horse is sent now: one CoopHorse a player)
    bool riding = rkind > MOUNT_HORSE;
    float me[3];
    memcpy(me, (void *)(uintptr_t)(pinfo + PINFO_POS), 12);
    if (mt_tx.part.actor && !held_alive(&mt_tx.part)) mt_forget();
    if (riding && !mt_tx.riding && mt_tx.part.actor && rkind != mt_tx.kind) mt_forget();  // (another kind now)
    if (riding && !mt_tx.part.actor && now >= mt_tx.find_ns) {  // (find the mount being mounted / ridden)
        memset(&mt_find, 0, sizeof mt_find);
        memcpy(mt_find.at, me, 12);
        mt_find.kinds = 1u << rkind;
        mt_find.got.best = mount_find_m(rkind);
        walk_actors(c, pa, mt_want, mt_seen);
        if (mt_find.got.actor) {
            char pup[48];
            horse_puppet(mt_find.got.name, pup);
            static char said[48];
            if (!pup[0]) {  // (the overlay has no puppet of it: nothing would show on the other phone either)
                if (strcmp(said, mt_find.got.name))
                    snprintf(said, sizeof said, "%s", mt_find.got.name),
                        LOG("[coop] mounts: %s (%s) ridden, but the overlay has no Dm_CoopH_ puppet for it: not sent\n",
                            mt_find.got.name, mount_kind_name[rkind]);
            } else {
                mt_tx.part = mt_find.got, mt_tx.kind = rkind, mt_tx.ridden_ns = now;
                LOG("[coop] mounts: %s (%s, %.1f m away) ridden\n", mt_tx.part.name, mount_kind_name[rkind], mt_find.got.best);
            }
        }
        if (!mt_tx.part.actor) mt_tx.find_ns = now + 250000000ull;  // (nothing near: look again in a moment)
    }
    if (!mt_tx.part.actor) return;
    uint64_t body = mt_tx.part.actor;
    float hm[12];
    memcpy(hm, (void *)(uintptr_t)(body + ACTOR_MTX), sizeof hm);
    float dx = hm[3] - me[0], dy = hm[7] - me[1], dz = hm[11] - me[2], dist = sqrtf(dx * dx + dy * dy + dz * dz);
    if (riding && !mt_tx.riding && dist > mount_find_m(mt_tx.kind) + 2.0f) {  // (mounting another one than the one sent)
        mt_forget();
        return;
    }
    if (riding) mt_tx.ridden_ns = now;
    else if (now - mt_tx.ridden_ns > (uint64_t)(MOUNT_KEEP_S * 1e9) || dist > MOUNT_KEEP_M) {
        mt_forget();
        return;
    }
    if (riding != mt_tx.riding) LOG("[coop] mounts: %s %s (AS %s)\n", riding ? "riding" : "got off", mt_tx.part.name, as);
    mt_tx.riding = riding;
    CoopHorse h;
    memset(&h, 0, sizeof h);
    h.flags = COOP_HORSE_SHOWN;
    snprintf(h.body, sizeof h.body, "%s", mt_tx.part.name);
    memcpy(h.mtx, hm, sizeof hm);
    float v[3];
    memcpy(v, (void *)(uintptr_t)(body + ACTOR_VEL), 12);
    for (int i = 0; i < 3; i++) h.vel[i] = isfinite(v[i]) && fabsf(v[i]) <= 20 ? v[i] : 0;
    int tn;
    const char *const *tab = mount_as_table(mt_tx.kind, &tn);
    for (int s = 0; s < COOP_HORSE_SLOTS; s++) {  // (the newest started layer of each slot: it cross-fades on another layer)
        int cl = mt_tx.cur_layer[s];
        for (int l = 0; l < HORSE_LAYERS; l++) {
            uint64_t r = as_layer_rec(body, s, l), li = r && as_layer_name(r)[0] ? LD64(r + 0x18) : 0;
            if (li && li != mt_tx.layer_inst[s][l]) cl = l;
            mt_tx.layer_inst[s][l] = li;
        }
        if (!mt_tx.layer_inst[s][cl])
            for (int l = 0; l < HORSE_LAYERS; l++)
                if (mt_tx.layer_inst[s][l]) { cl = l; break; }
        mt_tx.cur_layer[s] = (int8_t)cl;
        uint64_t rec = as_layer_rec(body, s, cl);
        const char *n = as_layer_name(rec);
        uint64_t inst = rec ? LD64(rec + 0x18) : 0;
        if (strncmp(n, mt_tx.as_last[s], sizeof mt_tx.as_last[s])) {
            snprintf(mt_tx.as_last[s], sizeof mt_tx.as_last[s], "%s", n);
            mt_tx.as[s] = (uint8_t)mt_table_index(tab, tn, n);
            if (n[0] && !mt_tx.as[s]) LOG("[coop] mounts: slot %d plays %s, not in the %s AS table (not sent)\n", s, n, mount_kind_name[mt_tx.kind]);
        } else if (mt_tx.as[s] && inst && mt_tx.inst_last[s] && inst != mt_tx.inst_last[s]) {
            mt_tx.seq[s]++;
        }
        mt_tx.inst_last[s] = inst;
        h.as[s] = mt_tx.as[s], h.seq[s] = mt_tx.seq[s];
    }
    uint64_t hold = asin_holder(body);  // (its AS inputs: every registered float / int kind, and the bools)
    for (int k = 0; hold && k < 66 && h.n_in < COOP_HORSE_INPUTS; k++) {
        bool is_float = false, is_int = k == 42 || k == 43;
        for (int i = 0; i < COOP_ASIN_FLOATS; i++) is_float |= asin_float_kinds[i] == k;
        if (!is_float && !is_int) continue;
        uint64_t sl = asin_slot(hold, k);
        if (!sl) continue;
        uint32_t raw = LD32(sl);
        if (is_float) {
            float f;
            memcpy(&f, &raw, 4);
            if (!isfinite(f) || fabsf(f) > 100000) raw = 0;
        }
        h.in_kind[h.n_in] = (uint8_t)k, h.in_val[h.n_in] = raw, h.n_in++;
    }
    uint64_t sb = hold ? asin_slot(hold, 66) : 0, bv = sb ? LD64(sb) : 0;
    if (in_window(bv)) h.bools = LD64(bv);
    if (riding && mt_tx.kind != MOUNT_SEAL) {  // (the rider relative to the mount's matrix; a seal's surfer is not seated)
        float pm[12], inv[12], rel[12];
        memcpy(pm, (void *)(uintptr_t)(pa + ACTOR_MTX), sizeof pm);
        if (mtx_inv(hm, inv)) {
            mtx_mul(inv, pm, rel);
            bool ok = true;
            for (int i = 0; i < 12 && ok; i++) ok = isfinite(rel[i]) && fabsf(rel[i]) <= ((i & 3) == 3 ? 10.0f : 1.5f);
            if (ok) memcpy(h.rel, rel, sizeof rel), h.flags |= COOP_HORSE_RIDDEN;
        }
    }
    if (!coop_horse_ok(&h)) {
        static unsigned said;
        if (said++ < 5) LOG("[coop] mounts: state of %s failed the check, not sent\n", h.body);
        return;
    }
    if (memcmp(h.as, mt_tx.sent.as, sizeof h.as)) {
        char line[300] = "";
        for (int s = 0; s < COOP_HORSE_SLOTS; s++)
            if (h.as[s] && h.as[s] < tn) snprintf(line + strlen(line), sizeof line - strlen(line), " %d=%s", s, tab[h.as[s]]);
        static unsigned said;
        if (said++ < 30) LOG("[coop] mounts sent AS:%s\n", line);
    }
    mt_tx.sent = h;
    coop_net_set_horse(&h);
}

// ---- the receiver: one puppet (and one set of cycle nodes) per figure
typedef struct {
    Pup p;
    uint8_t as[COOP_HORSE_SLOTS], seq[COOP_HORSE_SLOTS];
    bool ready;
    float pos[3], rot[9], rel[12], mtx_prev[12];
    bool placed, rel_have, riding, have_prev, twin;
    uint64_t last_ns, twin_ns;
    int kind;
    uint32_t loads;
    struct {  // the Master Cycle's wheels and handlebar
        uint64_t actor;
        uint32_t id;
        AvNode node[CYC_BONES];
        float axis[CYC_BONES][3], h0[2], done[CYC_BONES], steer, steer_seen, spin_f, spin_r, prev[12];
        bool have_prev;
    } cyc;
} MtRx;
static MtRx mt_rx[FIGURES];
static const char *const mt_cyc_bone[CYC_BONES] = {"Wheel_F", "Wheel_R", "Handle"};

static struct { float at[3]; const char *name; bool found; } mt_twin;
static int mt_twin_want(const char *n) { return mount_kind(n) > MOUNT_HORSE ? 1 : -1; }
static void mt_twin_seen(uint64_t a, const char *name) {
    float p[3];
    if (mt_twin.found || strcmp(name, mt_twin.name) || enemy_dist(a, mt_twin.at, p) >= MOUNT_TWIN_M) return;
    for (int f = 0; f < FIGURES; f++)
        if (mt_rx[f].p.o.actor == a) return;
    mt_twin.found = true;
}

static void mt_cyc_drop(Cpu *c, MtRx *r, bool actor_ok) {
    for (int i = 0; i < CYC_BONES; i++) avx_node_unlink(c, &r->cyc.node[i], actor_ok && r->cyc.actor == r->p.o.actor);
    memset(&r->cyc, 0, sizeof r->cyc);
}
// The direction w (world) in the bone's own frame (bone matrix rows: world = R * local, so local = R^T w), unit.
static bool mt_cyc_local_axis(const float b[12], const float w[3], float out[3]) {
    float l[3];
    for (int j = 0; j < 3; j++) l[j] = b[j] * w[0] + b[4 + j] * w[1] + b[8 + j] * w[2];
    float n = sqrtf(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]);
    if (!(n > 1e-4f) || !isfinite(n)) return false;
    for (int j = 0; j < 3; j++) out[j] = l[j] / n;
    return true;
}
// (after the puppet was placed on m this frame) from the puppet's own movement: the wheels roll (angle += forward distance /
// 0.45 m) and the handlebar steers like a bicycle (steer = atan(wheelbase * yaw rate / speed), clamped, smoothed). The puppet
// plays no AS, so nothing resets these bones each frame and the game's M * D accumulates: D is the step still missing.
static void mt_cyc_frame(Cpu *c, MtRx *r, uint64_t body, const float m[12], double dt, uint64_t pinfo) {
    if (!mount_cyclefx_on() || !avx_bmod_ok() || !body || r->p.frames < 6 || !owned_alive(&r->p.o, pinfo)) return;
    uint32_t id = LD32(body + PROC_ID);
    if (r->cyc.actor != body || r->cyc.id != id) {
        memset(&r->cyc, 0, sizeof r->cyc);  // (a new puppet: its list is another; the old nodes are abandoned)
        r->cyc.actor = body, r->cyc.id = id;
    }
    if (r->cyc.have_prev) {
        float d[3] = {m[3] - r->cyc.prev[3], m[7] - r->cyc.prev[7], m[11] - r->cyc.prev[11]};
        float fl = sqrtf(m[2] * m[2] + m[6] * m[6] + m[10] * m[10]);
        float v = fl > 1e-4f ? (d[0] * m[2] + d[1] * m[6] + d[2] * m[10]) / fl : 0;  // (forward distance this frame)
        if (fabsf(v) > 5.0f) v = 0;                                                    // (a jump of the puppet: no spin)
        float yaw = atan2f(m[2], m[10]), yawp = atan2f(r->cyc.prev[2], r->cyc.prev[10]), dy = yaw - yawp;
        while (dy > 3.14159265f) dy -= 6.2831853f;
        while (dy < -3.14159265f) dy += 6.2831853f;
        r->cyc.spin_f = fmodf(r->cyc.spin_f + v / CYC_WHEEL_R, 6.2831853f);
        r->cyc.spin_r = fmodf(r->cyc.spin_r + v / CYC_WHEEL_R, 6.2831853f);
        if (fabsf(v) > 0.003f) {
            float want = atanf(CYC_WHEELBASE * dy / v);
            want = want > CYC_STEER_MAX ? CYC_STEER_MAX : want < -CYC_STEER_MAX ? -CYC_STEER_MAX : want;
            r->cyc.steer += (want - r->cyc.steer) * (float)(dt * 8 > 1 ? 1 : dt * 8);
        }
        if (!isfinite(r->cyc.steer)) r->cyc.steer = 0;
        if (!isfinite(r->cyc.spin_f) || !isfinite(r->cyc.spin_r)) r->cyc.spin_f = r->cyc.spin_r = 0;
    }
    float lastm[12];  // (last frame's matrix: the bones read now were posed with it)
    bool last_ok = r->cyc.have_prev;
    memcpy(lastm, r->cyc.prev, sizeof lastm);
    memcpy(r->cyc.prev, m, sizeof r->cyc.prev);
    r->cyc.have_prev = true;
    static unsigned said;
    for (int i = 0; i < CYC_BONES; i++) {
        AvNode *n = &r->cyc.node[i];
        if (n->failed) continue;
        if (!n->on) {  // (its axis is read first, while no D of ours is on the bone)
            float b[12], w[3];
            if (!bone_matrix(c, body, mt_cyc_bone[i], b)) continue;  // (not posed yet)
            if (i == 2) w[0] = m[1], w[1] = m[5], w[2] = m[9];       // the cycle's up (the handlebar turns about it)
            else w[0] = m[0], w[1] = m[4], w[2] = m[8];              // its x axis (the wheels' axle)
            if (!mt_cyc_local_axis(b, w, r->cyc.axis[i])) continue;
            if (i == 2) {  // (the handle's rest direction: its up axis, across the cycle's x / z)
                float u[3] = {b[1], b[5], b[9]};
                r->cyc.h0[0] = u[0] * m[0] + u[1] * m[4] + u[2] * m[8], r->cyc.h0[1] = u[0] * m[2] + u[1] * m[6] + u[2] * m[10];
                if (r->cyc.h0[0] * r->cyc.h0[0] + r->cyc.h0[1] * r->cyc.h0[1] < 0.01f) r->cyc.h0[0] = r->cyc.h0[1] = 0;
            }
            r->cyc.done[i] = 0;
            bool ok = avx_node_link(c, n, body, mt_cyc_bone[i]);
            if (said++ < 12) LOG("[coop] mounts: cycle %s modifier %s\n", mt_cyc_bone[i], ok ? "linked" : "NOT linked");
            if (!ok) continue;
        }
        float want = i == 0 ? r->cyc.spin_f : i == 1 ? r->cyc.spin_r : r->cyc.steer, step = want - r->cyc.done[i];
        if (i == 2) {  // (the handlebar: the target minus the angle it shows now, read from its bone posed last frame)
            float b[12];
            step = 0;
            if (last_ok && (r->cyc.h0[0] != 0 || r->cyc.h0[1] != 0) && bone_matrix(c, body, mt_cyc_bone[i], b)) {
                float u[3] = {b[1], b[5], b[9]};
                float hx = u[0] * lastm[0] + u[1] * lastm[4] + u[2] * lastm[8], hz = u[0] * lastm[2] + u[1] * lastm[6] + u[2] * lastm[10];
                float seen = atan2f(r->cyc.h0[1] * hx - r->cyc.h0[0] * hz, r->cyc.h0[0] * hx + r->cyc.h0[1] * hz);
                if (isfinite(seen)) r->cyc.steer_seen = seen, step = want - seen;
            }
        }
        while (step > 3.14159265f) step -= 6.2831853f;
        while (step < -3.14159265f) step += 6.2831853f;
        if (!isfinite(step)) step = 0;
        r->cyc.done[i] = want;
        float zero[3] = {0, 0, 0}, D[12];
        avx_rot_about(r->cyc.axis[i], step, zero, D);
        memcpy((void *)(uintptr_t)(n->node + 0x68), D, 48);
    }
}

// Deletes the puppet of figure f (also the figure's removal: pups_drop calls this)
static void mounts_drop(Cpu *c, int f, uint64_t pinfo) {
    MtRx *r = &mt_rx[f];
    bool alive = owned_alive(&r->p.o, pinfo);
    if (r->cyc.actor) mt_cyc_drop(c, r, alive);
    if (alive) {
        LOG("[coop] player %d: %s puppet %s deleted\n", fig[f].pid, mount_kind_name[r->kind], r->p.name);
        despawn_now(c, r->p.o.actor);
    }
    uint32_t loads = r->loads;
    memset(r, 0, sizeof *r);
    r->loads = loads;
}

// (receiver, net_frame, per figure, after horse_frame and before armor_frame) the figure's non-horse mount and rider
static void mounts_frame(Cpu *c, int f, uint64_t pinfo) {
    if (!horse_on()) return;
    MtRx *r = &mt_rx[f];
    if (load_count != r->loads) {  // (a save load: every actor is gone)
        memset(r, 0, sizeof *r);
        r->loads = load_count;
    }
    if (load_on || !share_in_world()) return;
    uint64_t now = plat_now_ns();
    bool quiet = share_paused() || framepace_in_event();
    CoopHorse h;
    double age = 1e9;
    coop_net_view(fig[f].pid);
    bool got = coop_net_remote_horse(&h, &age);
    coop_net_view(-1);
    bool av = fig[f].avatar && fig[f].born && net_frames - fig[f].born >= 6 && owned_alive(&fig[f].o, pinfo);
    int kind = av && got && age < 1.0 && (h.flags & COOP_HORSE_SHOWN) ? mount_kind(h.body) : -1;
    bool show = kind > MOUNT_HORSE && mount_kind_on(kind);
    if (show && r->p.o.actor && kind != r->kind && !quiet) {  // (another kind than the one shown)
        mounts_drop(c, f, pinfo);
        r->loads = load_count;
    }
    if (show) {
        if (kind != r->kind) LOG("[coop] player %d: the mount is a %s (%s)\n", fig[f].pid, mount_kind_name[kind], h.body);
        r->kind = kind;
    }
    if (show && !(h.flags & COOP_HORSE_RIDDEN)) {  // (hidden when the same actor stands in our world too)
        if (now >= r->twin_ns) {
            r->twin_ns = now + 300000000ull;
            mt_twin.at[0] = h.mtx[3], mt_twin.at[1] = h.mtx[7], mt_twin.at[2] = h.mtx[11];
            mt_twin.name = h.body, mt_twin.found = false;
            uint64_t pa = LD64(pinfo + PINFO_PLAYER);
            if (in_window(pa)) walk_actors(c, pa, mt_twin_want, mt_twin_seen);
            if (mt_twin.found != r->twin)
                LOG("[coop] player %d: %s %s\n", fig[f].pid, h.body, mt_twin.found ? "stands here in our world too: hidden" : "shown");
            r->twin = mt_twin.found;
        }
        if (r->twin) show = false;
    } else {
        r->twin = false, r->twin_ns = 0;
    }
    if (!show) {
        if (r->p.o.actor && !quiet) mounts_drop(c, f, pinfo);
        return;
    }
    char want[48];
    horse_puppet(h.body, want);
    bool made = false;
    if (!horse_pup_need(c, f, pinfo, &r->p, want, quiet, &made) || !owned_alive(&r->p.o, pinfo)) return;
    // place: smoothed toward the sent matrix (packets come 20 times a second)
    double dt = r->last_ns && now > r->last_ns ? (now - r->last_ns) / 1e9 : 1 / 60.0;
    r->last_ns = now;
    float k = (float)(dt * 12 > 1 ? 1 : dt * 12), d2 = 0;
    float tp[3] = {h.mtx[3], h.mtx[7], h.mtx[11]}, tr[9] = {h.mtx[0], h.mtx[1], h.mtx[2], h.mtx[4], h.mtx[5], h.mtx[6],
                                                            h.mtx[8], h.mtx[9], h.mtx[10]};
    for (int i = 0; i < 3; i++) d2 += (tp[i] - r->pos[i]) * (tp[i] - r->pos[i]);
    if (!r->placed || d2 > 20 * 20) k = 1;  // (new, or far: jump there)
    for (int i = 0; i < 3; i++) r->pos[i] += (tp[i] - r->pos[i]) * k;
    for (int i = 0; i < 9; i++) r->rot[i] += (tr[i] - r->rot[i]) * k;
    horse_orthonormal(r->rot);
    r->placed = true;
    float m[12] = {r->rot[0], r->rot[1], r->rot[2], r->pos[0], r->rot[3], r->rot[4], r->rot[5], r->pos[1],
                   r->rot[6], r->rot[7], r->rot[8], r->pos[2]};
    uint64_t body = r->p.o.actor;
    memcpy(r->mtx_prev, (void *)(uintptr_t)(body + ACTOR_MTX), sizeof r->mtx_prev);
    r->have_prev = r->p.frames > 0;
    memcpy((void *)(uintptr_t)(body + ACTOR_MTX), m, sizeof m);
    memcpy((void *)(uintptr_t)(body + ACTOR_MTX2), m, sizeof m);
    r->p.frames++;
    bool ready = r->p.frames >= 6, resync = ready && !r->ready;  // (its AS and model are ready by then)
    r->ready = ready;
    if (!ready) return;
    if (kind == MOUNT_CYCLE) mt_cyc_frame(c, r, body, m, dt, pinfo);
    horse_write_inputs(body, &h);
    int tn;
    const char *const *tab = mount_as_table(kind, &tn);
    for (int s = 0; s < COOP_HORSE_SLOTS; s++) {
        uint8_t as = h.as[s] < tn ? h.as[s] : 0;  // (an index past this kind's table: nothing)
        if (!resync && as == r->as[s] && h.seq[s] == r->seq[s]) continue;
        if (as) play_as(c, body, tab[as], s, 0);
        else if (r->as[s]) stop_as(c, body, s, 0);
        if (as != r->as[s] && (horse_log() || s == 0)) LOG("[coop] player %d: %s puppet slot %d %s\n", fig[f].pid, mount_kind_name[kind], s, as ? tab[as] : "(stopped)");
        r->as[s] = as, r->seq[s] = h.seq[s];
    }
    // the rider: the figure on the puppet (relative to its matrix)
    bool ride = (h.flags & COOP_HORSE_RIDDEN) != 0;
    if (ride != r->riding) LOG("[coop] player %d: figure %s the %s puppet\n", fig[f].pid, ride ? "seated on" : "no longer on", mount_kind_name[kind]);
    r->riding = ride;
    if (!ride) {
        r->rel_have = false;
        return;
    }
    if (!r->rel_have) memcpy(r->rel, h.rel, sizeof r->rel), r->rel_have = true;
    for (int i = 0; i < 12; i++) r->rel[i] += (h.rel[i] - r->rel[i]) * k;
    float am[12];
    mtx_mul(m, r->rel, am);
    for (int i = 0; i < 12; i++)
        if (!isfinite(am[i])) return;
    memcpy((void *)(uintptr_t)(fig[f].o.actor + ACTOR_MTX), am, sizeof am);
    memcpy((void *)(uintptr_t)(fig[f].o.actor + ACTOR_MTX2), am, sizeof am);
    fig[f].pos[0] = am[3], fig[f].pos[1] = am[7], fig[f].pos[2] = am[11];  // (the armor, gear and name tag follow)
    fig[f].yaw = atan2f(am[2], am[0]) * 57.29578f;
}

// (rt_coop_frame: no world: loading, or the title screen) every actor is gone
static void mounts_not_in_world(void) {
    memset(&mt_tx, 0, sizeof mt_tx);
    memset(mt_rx, 0, sizeof mt_rx);
}
// (coop_reset: the game rebooted: its actors and guest memory are gone)
static void mounts_reset(void) {
    memset(&mt_tx, 0, sizeof mt_tx);
    memset(mt_rx, 0, sizeof mt_rx);
    memset(&mt_find, 0, sizeof mt_find);
}
