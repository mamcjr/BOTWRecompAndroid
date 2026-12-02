// Part of runtime/coop.c (included there after coop_pvp.inc, same translation unit): the other players' figures and puppets keep
// animating while an event holds our own Link.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind Recomp
// contributors): runtime/coop/evcalm.inc (EVANIM: evanim_job, evanim_frame) and the call in runtime/coop/enemies.inc (thaw_call).
//
// What the reference observed (probe 2026-11-18): while an event pauses the other actors, the game calls the "paused" variants of
// each actor's per-frame jobs and not the normal ones. Of the six jobs of coop_enemies.inc's thaw_jobs, 1, 2 and 4 run then and
// 0, 3 and 5 do not (job 1, 0x700151f8ec, only freezes the AS: its time stays 0, while job 0, 0x700151f090, is the full calc
// with the AS update). The reference hooks all six globally and, for a figure of its set, calls the normal job 0, 3, 5 in place of
// the paused 1, 2, 4 (EVANIM_BITS 0x16 = jobs 1, 2, 4).
// Here no job is hooked. The jobs are delegates stored inside the actor ({vtable, obj = the actor, method pointer, adj}; see
// follow_begin in coop_enemies.inc), and the actor holds one for the paused and one for the normal variant. While an event runs
// here, the slot holding paused job 1 / 2 / 4 gets the method pointer of job 0 / 3 / 5; the game thread puts them back when the event
// is over, the actor goes away or the scene changes (only a slot still holding our value, only in the same live actor: vtable
// unchanged). The call is the same one the reference makes (same x0 = the actor, the normal job's code).
// Not verified on a phone (2026-12-01): that the paused variants really sit in separate delegate slots of a figure's actors (the
// log line says how many slots were swapped per actor group); if none is found, nothing changes. The flags the event sets on
// an actor (+0x518 bit 0x400, +0x524 bit 31) are not touched, as in the reference.
//
// Which actors: the figure's avatar and its armor, gear, held-item, horse and mount puppets. Only a figure made before the event
// (none is made during one: spawn_turn). SAVAGEWIND_COOP_EVANIM=0: off. SAVAGEWIND_COOP_EVANIM_BITS=<mask>: which paused jobs are
// swapped (bit i = job i, default 0x16; tests).

#define EVANIM_MAX (FIGURES * 24)
static const int8_t evanim_normal[THAW_JOBS] = {-1, 0, 3, -1, 5, -1};  // paused job i -> the normal job that does the work
static struct {
    uint64_t actor, vtable;
    uint16_t off[4];
    uint8_t to[4], from[4], n;
} evanim_set[EVANIM_MAX];
static int evanim_n;
static uint32_t evanim_bits = 0x16;

static bool evanim_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("SAVAGEWIND_COOP_EVANIM"), *b = getenv("SAVAGEWIND_COOP_EVANIM_BITS");
        on = !(e && !strcmp(e, "0"));
        if (b && *b) evanim_bits = (uint32_t)strtoul(b, NULL, 0);
    }
    return on;
}

// The slots of actor a holding a paused job are pointed at the normal one (same scan as follow_begin)
static void evanim_swap(uint64_t a) {
    if (evanim_n >= EVANIM_MAX || !in_window(a) || !in_window(a + DELEGATE_TO)) return;
    for (int k = 0; k < evanim_n; k++)
        if (evanim_set[k].actor == a) return;
    typeof(evanim_set[0]) *e = &evanim_set[evanim_n];
    memset(e, 0, sizeof *e);
    e->actor = a, e->vtable = LD64(a);
    for (uint64_t off = DELEGATE_FROM; off < DELEGATE_TO && e->n < 4; off += 8) {
        uint64_t v = LD64(a + off);
        if (v < G(0x7000000000ull) || v >= G(0x7003000000ull) || LD64(a + off - 8) != a) continue;
        for (int j = 0; j < THAW_JOBS; j++)
            if (v == G(thaw_jobs[j]) && evanim_normal[j] >= 0 && ((evanim_bits >> j) & 1)) {
                e->off[e->n] = (uint16_t)off, e->from[e->n] = (uint8_t)j, e->to[e->n++] = (uint8_t)evanim_normal[j];
                ST64(a + off, G(thaw_jobs[evanim_normal[j]]));
                break;
            }
    }
    evanim_n++;  // (kept even with no slot: not scanned again this event)
}
static void evanim_restore(void) {
    int slots = 0;
    for (int k = 0; k < evanim_n; k++) {
        typeof(evanim_set[0]) *e = &evanim_set[k];
        if (!in_window(e->actor) || LD64(e->actor) != e->vtable) continue;
        for (int i = 0; i < e->n; i++) {
            uint64_t at = e->actor + e->off[i];
            if (LD64(at) == G(thaw_jobs[e->to[i]])) ST64(at, G(thaw_jobs[e->from[i]])), slots++;
        }
    }
    evanim_n = 0;
    (void)slots;
}
static void evanim_pup(const Pup *p, uint64_t pinfo) {
    Pup *q = (Pup *)p;
    if (q->o.actor && owned_alive(&q->o, pinfo)) evanim_swap(q->o.actor);
}

// Game thread, once a frame after the figures
static void evanim_frame(uint64_t pinfo) {
    static bool was;
    bool run = evanim_on() && framepace_in_event();
    if (!run) {
        if (evanim_n) {
            int slots = 0, actors = evanim_n;
            for (int k = 0; k < evanim_n; k++) slots += evanim_set[k].n;
            evanim_restore();
            LOG("[coop] evanim: event over, %d actors, %d job slots put back\n", actors, slots);
        }
        was = false;
        return;
    }
    for (int f = 0; f < FIGURES; f++) {
        if (fig[f].pid < 0 || !owned_alive(&fig[f].o, pinfo)) continue;
        evanim_swap(fig[f].o.actor);
        for (int i = 0; i < COOP_ARMOR_SLOTS; i++) evanim_pup(&fig[f].pup[i], pinfo);
        for (int i = 0; i < COOP_GEAR_COUNT; i++) evanim_pup(&fig[f].gear[i], pinfo);
        for (int i = 0; i < HORSE_PARTS; i++) evanim_pup(&horse_rx[f].p[i], pinfo);
        for (int i = 0; i < COOP_HELD_ITEMS; i++) evanim_pup(&avf[f].held[i], pinfo);
        evanim_pup(&avf[f].step, pinfo);
        evanim_pup(&mt_rx[f].p, pinfo);
    }
    if (!was) {
        int slots = 0;
        for (int k = 0; k < evanim_n; k++) slots += evanim_set[k].n;
        LOG("[coop] evanim: an event runs, %d actors, %d paused job slots now run the normal job (bits %x)\n", evanim_n, slots,
            evanim_bits);
        was = evanim_n > 0;
    }
}
static void evanim_reset(void) { evanim_n = 0; }  // (RT_ON_RESET: the guest's memory is gone, nothing to put back)
static void evanim_not_in_world(void) { evanim_restore(); }
