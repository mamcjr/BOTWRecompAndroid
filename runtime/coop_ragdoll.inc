// Part of runtime/coop.c (included there after coop_avatar.inc, same translation unit; uses its bone-modifier calls
// (AVX_BMOD_*), avx_orthonormal and the bone_matrix / mtx_* helpers of coop.c): the other players' Links copy a tumbling
// player's ragdoll pose. Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026
// Revivedx and the Savage Wind Recomp contributors): runtime/coop/ragdoll.inc.
//
// A hard hit (DamageL) throws Link into Havok ragdoll: the AS SlippingDown* / DeadRagdoll are one static pose and the physics
// bodies drive the bones. The figures have no ragdoll, so without this the other Link holds the stiff pose and slides.
//
// Sender (rg_publish, every frame, net_frame after astree_send): while our player plays DamageL / SlippingDown* / DeadRagdoll
// the world matrices of rg_bones[] (bone_matrix: the pose the model draws) go out relative to the frame F built from the
// position and yaw the state packet sends: rotation quaternions plus Skl_Root's position (coop_net_set_pose, the existing
// "SWCR" datagram, protocol 48), then a 0.4 s tail with flags 0 so the receivers blend out. Every other player gets it (the
// host relays it, coop_net.c).
//
// Receiver (ragdoll_frame, once per figure, after figure_animate / avx_frame): one bone-modifier node per bone on the figure
// and on each of its armor puppets. The game applies a node after the animation: the bone's local matrix L becomes L * D.
// For bone c with the listed ancestor p (the model's skeleton, parent index u16 at +0x1a of each 0x50-byte bone record):
//   chain = Wp^-1 * Wc * Dc_prev^-1;  D = chain^-1 * S,  S = [Rp_target^T * Rc_target | chain.t]   (a pure turn)
// and for Skl_Root (ancestor = the figure's matrix of last frame): chain = A_prev^-1 * Wroot * D_prev^-1,
// S = [R_target | root_target]. Blended in over 0.15 s, out over 0.35 s (D slerped toward the identity).
//
// Left out: the dev command `coop ragdev` (here: LARECOMP_COOP_RAGDEV=<seconds> sends our pose that long after the world
// came up, whatever the AS, to compare on the other phone). The bone-modifier node pool of the reference is here too but
// private (rg_pool), with a 60 s quarantine, because the avatar's nodes (avx_node_make) are never reused.
// Rules: nothing is sent or applied while a save loads (load_on) or before the world has been up for SHARE_SETTLE_NS;
// a load or a new avatar drops every node (they go to the quarantine, never to a live actor's list again). Game code:
// 1.9.0 only; the bone-modifier calls are first-word checked by avx_bmod_ok.
// SAVAGEWIND_COOP_RAGDOLL=0: off (nothing sent, nothing applied).
//
// Game side: the avatar's model actor+0x4e0, its units *(model+0x40), unit **(units+u*8), skeleton **(*(unit+0x118)), bones
// *(skeleton+0x18) of 0x50 bytes each: +0x18 index, +0x1a parent (0xffff: none). A bound node: +8 = 1, +0x60 the unit and
// +0x62 the bone index (int16), +0x68 its 3x4 matrix.

#define RG_TAIL_NS 400000000ull
#define RG_IN_S 0.15f
#define RG_OUT_S 0.35f
#define RG_POOL 600
#define RG_ALLOC_MAX 1200       // (nodes ever made, 0x140 bytes each: the guest heap never frees; 1200 = 375 KB)
#define RG_QUARANTINE_NS 60000000000ull

static const char *const rg_bones[COOP_POSE_BONES] = {
    "Skl_Root", "Waist", "Spine_1", "Spine_2", "Neck", "Head",
    "Clavicle_L", "Arm_1_L", "Arm_2_L", "Wrist_L", "Clavicle_R", "Arm_1_R", "Arm_2_R", "Wrist_R",
    "Leg_1_L", "Leg_2_L", "Ankle_L", "Toe_L", "Leg_1_R", "Leg_2_R", "Ankle_R", "Toe_R"};
// (guessed hierarchy, only when the model's skeleton cannot be read: list index of the parent, -1 = the figure's frame)
static const int8_t rg_parent_guess[COOP_POSE_BONES] = {-1, 0, 1, 2, 3, 4, 3, 6, 7, 8, 3, 10, 11, 12, 1, 14, 15, 16, 1, 18, 19, 20};

static bool rg_on(void) {
    static int on = -1;
    if (on < 0) {
        on = share_sw("SAVAGEWIND_COOP_RAGDOLL");
        LOG("[coop] ragdoll: the other players' tumbles shown (and ours sent): %s\n", on ? "on" : "off");
    }
    return on;
}

// ---- quaternions (x, y, z, w) and 3x3 rotations (rows of 3)
static void rg_q_from_r9(const float r[9], float q[4]) {
    float t = r[0] + r[4] + r[8];
    if (t > 0) {
        float s = sqrtf(t + 1) * 2;
        q[3] = s / 4, q[0] = (r[7] - r[5]) / s, q[1] = (r[2] - r[6]) / s, q[2] = (r[3] - r[1]) / s;
    } else if (r[0] > r[4] && r[0] > r[8]) {
        float s = sqrtf(1 + r[0] - r[4] - r[8]) * 2;
        q[3] = (r[7] - r[5]) / s, q[0] = s / 4, q[1] = (r[1] + r[3]) / s, q[2] = (r[2] + r[6]) / s;
    } else if (r[4] > r[8]) {
        float s = sqrtf(1 + r[4] - r[0] - r[8]) * 2;
        q[3] = (r[2] - r[6]) / s, q[0] = (r[1] + r[3]) / s, q[1] = s / 4, q[2] = (r[5] + r[7]) / s;
    } else {
        float s = sqrtf(1 + r[8] - r[0] - r[4]) * 2;
        q[3] = (r[3] - r[1]) / s, q[0] = (r[2] + r[6]) / s, q[1] = (r[5] + r[7]) / s, q[2] = s / 4;
    }
}
static void rg_q_norm(float q[4]) {
    float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (!(l > 1e-6f)) { q[0] = q[1] = q[2] = 0, q[3] = 1; return; }
    for (int k = 0; k < 4; k++) q[k] /= l;
}
static void rg_r9_from_q(const float q0[4], float r[9]) {
    float q[4] = {q0[0], q0[1], q0[2], q0[3]};
    rg_q_norm(q);
    float x = q[0], y = q[1], z = q[2], w = q[3];
    r[0] = 1 - 2 * (y * y + z * z), r[1] = 2 * (x * y - z * w), r[2] = 2 * (x * z + y * w);
    r[3] = 2 * (x * y + z * w), r[4] = 1 - 2 * (x * x + z * z), r[5] = 2 * (y * z - x * w);
    r[6] = 2 * (x * z - y * w), r[7] = 2 * (y * z + x * w), r[8] = 1 - 2 * (x * x + y * y);
}
static void rg_q_slerp(const float a[4], const float b0[4], float t, float o[4]) {
    float b[4] = {b0[0], b0[1], b0[2], b0[3]}, d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    if (d < 0) d = -d, b[0] = -b[0], b[1] = -b[1], b[2] = -b[2], b[3] = -b[3];
    if (d > 1) d = 1;
    float wa = 1 - t, wb = t;
    if (d < 0.9995f) {
        float th = acosf(d), s = sinf(th);
        wa = sinf((1 - t) * th) / s, wb = sinf(t * th) / s;
    }
    float r[4];
    for (int k = 0; k < 4; k++) r[k] = wa * a[k] + wb * b[k];
    rg_q_norm(r);
    memcpy(o, r, sizeof r);  // (o may be a)
}
static void rg_r9_of(const float m[12], float r[9]) {
    r[0] = m[0], r[1] = m[1], r[2] = m[2], r[3] = m[4], r[4] = m[5], r[5] = m[6], r[6] = m[8], r[7] = m[9], r[8] = m[10];
}
static void rg_r9_tmul(const float a[9], const float b[9], float o[9]) {  // o = a^T * b
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) o[i * 3 + j] = a[i] * b[j] + a[3 + i] * b[3 + j] + a[6 + i] * b[6 + j];
}

// ---- nodes: made here, linked to a figure (or one of its puppets), put to the quarantine pool when that actor is gone
static struct { uint64_t node, at; } rg_pool[RG_POOL];
static int rg_pool_n;
static unsigned rg_allocs, rg_reused;
typedef struct { uint64_t node; bool on, failed, have_d; float d[12]; } RgNode;

static void rg_release(RgNode *n) {  // (its actor is gone or replaced: the node is never given to a live actor's list again)
    if (n->node && rg_pool_n < RG_POOL) rg_pool[rg_pool_n].node = n->node, rg_pool[rg_pool_n].at = plat_now_ns(), rg_pool_n++;
    memset(n, 0, sizeof *n);
}
static uint64_t rg_node_make(Cpu *c, const char *bone) {
    uint64_t m = 0, now = plat_now_ns();
    for (int i = 0; i < rg_pool_n; i++)
        if (now - rg_pool[i].at >= RG_QUARANTINE_NS) {
            m = rg_pool[i].node;
            rg_pool[i] = rg_pool[--rg_pool_n];
            rg_reused++;
            break;
        }
    if (!m) {
        if (rg_allocs >= RG_ALLOC_MAX) {
            static bool said;
            if (!said) said = true, LOG("[coop] ragdoll: %u bone-modifier nodes made, no more: the pose is not shown\n", rg_allocs);
            return 0;
        }
        m = (uint64_t)(uintptr_t)hle_alloc(0x140);
        rg_allocs += m != 0;
    }
    if (!m) return 0;
    memset((void *)(uintptr_t)m, 0, 0x140);
    Cpu saved = *c;
    c->x[0] = m;
    guest_call(c, G(AVX_BMOD_CTOR));
    *c = saved;
    size_t len = strlen(bone);
    memcpy((void *)(uintptr_t)(m + 0x110), bone, len + 1);  // (the name and its SafeString: kept by pointer)
    ST64(m + 0x100, LD64(G(A_SAFESTRING_VT_SLOT)) + 0x10);
    ST64(m + 0x108, m + 0x110);
    c->x[0] = m, c->x[1] = m + 0x100;
    guest_call(c, G(AVX_BMOD_NAME));
    *c = saved;
    return m;
}
static void rg_node_del(Cpu *c, uint64_t node, uint64_t actor) {
    Cpu saved = *c;
    c->x[0] = node, c->x[1] = actor + 0x4d8;
    guest_call(c, G(AVX_BMOD_DEL));
    *c = saved;
}
// Links the node for bone i into the actor's list; true when bound (a model without the bone: failed for good)
static bool rg_node_link(Cpu *c, RgNode *n, uint64_t actor, int i) {
    if (n->on) return true;
    if (n->failed) return false;
    if (!n->node && !(n->node = rg_node_make(c, rg_bones[i]))) return false;
    Cpu saved = *c;
    c->x[0] = actor, c->x[1] = n->node, c->x[2] = 0;
    guest_call(c, G(AVX_BMOD_ADD));
    *c = saved;
    n->on = LD8(n->node + 8) != 0;
    n->have_d = false;
    if (!n->on) n->failed = true;  // (not bound: the node stays ours, unused)
    return n->on;
}

// ---- sender
static bool rg_as(const char *as) {
    return !strncmp(as, "SlippingDown", 12) || !strcmp(as, "DeadRagdoll") || !strcmp(as, "DamageL");
}
static uint64_t rg_dev_until_ns;  // (LARECOMP_COOP_RAGDEV=<seconds>)
static void rg_publish(Cpu *c, uint64_t pinfo) {
    static bool sending, active_was;
    static uint64_t tail_until_ns, log_ns, world_ns;
    static unsigned said;
    uint64_t now = plat_now_ns(), pa = LD64(pinfo + PINFO_PLAYER);
    bool ok = rg_on() && in_window(pa) && in_window(pa + 0x2400) && !load_on && share_in_world() && avx_bmod_ok();
    const char *as = ok ? as_layer_name(as_layer_rec(pa, 0, 0)) : "";
    if (ok && !world_ns) {
        world_ns = now;
        const char *e = getenv("LARECOMP_COOP_RAGDEV");
        if (e && atoi(e) > 0) rg_dev_until_ns = now + (uint64_t)atoi(e) * 1000000000ull;
    }
    bool active = ok && (rg_as(as) || now < rg_dev_until_ns);
    if (active) tail_until_ns = now + RG_TAIL_NS;
    if (!ok || (!active && now >= tail_until_ns)) {
        if (sending) {
            coop_net_set_pose(NULL);
            if (said++ < 60) LOG("[coop] ragdoll: our Link is up again (AS %s): pose no longer sent\n", as[0] ? as : "-");
        }
        sending = active_was = false;
        return;
    }
    // F: the sent position (PlayerInfo +0x88) and yaw (the actor matrix), as net_frame / write_mtx make them
    float pos[3], am[12];
    memcpy(pos, (void *)(uintptr_t)(pinfo + PINFO_POS), 12);
    memcpy(am, (void *)(uintptr_t)(pa + ACTOR_MTX), sizeof am);
    if (!isfinite(am[0]) || !isfinite(am[2]) || !isfinite(pos[0] + pos[1] + pos[2])) return;
    float a = atan2f(am[2], am[0]), cs = cosf(a), sn = sinf(a);
    float f[12] = {cs, 0, sn, pos[0], 0, 1, 0, pos[1], -sn, 0, cs, pos[2]}, fi[12], fr[9];
    if (!mtx_inv(f, fi)) return;
    rg_r9_of(f, fr);
    CoopPose p;
    memset(&p, 0, sizeof p);
    p.flags = active ? COOP_POSE_ACTIVE : 0;
    p.count = COOP_POSE_BONES;
    for (int i = 0; i < COOP_POSE_BONES; i++) {
        float w[12], r9[9], rr[9], q[4];
        if (!bone_matrix(c, pa, rg_bones[i], w)) continue;
        rg_r9_of(w, rr);
        rg_r9_tmul(fr, rr, r9);  // (F's rotation^T * the bone's)
        avx_orthonormal(r9);
        rg_q_from_r9(r9, q);
        rg_q_norm(q);
        bool fine = true;
        for (int k = 0; k < 4; k++) fine = fine && isfinite(q[k]);
        if (!fine) continue;
        for (int k = 0; k < 4; k++) p.q[i][k] = (int16_t)lrintf(q[k] * 32767.0f);
        p.mask |= 1u << i;
        if (i == 0) {
            float rel[12];
            mtx_mul(fi, w, rel);
            p.root[0] = rel[3], p.root[1] = rel[7], p.root[2] = rel[11];
        }
    }
    for (int k = 0; k < 3; k++)
        if (!isfinite(p.root[k]) || fabsf(p.root[k]) > 20) p.root[k] = 0, p.mask &= ~1u;
    if (!(p.mask & 1u)) memset(p.q[0], 0, sizeof p.q[0]);
    if (!coop_pose_ok(&p)) return;
    coop_net_set_pose(&p);
    if (active && !active_was && said++ < 60) {
        int n = 0;
        for (int i = 0; i < COOP_POSE_BONES; i++) n += p.mask >> i & 1;
        LOG("[coop] ragdoll: our Link tumbles (AS %s%s): sending our pose, %d of %d bones\n", as, now < rg_dev_until_ns ? ", dev" : "", n,
            COOP_POSE_BONES);
    }
    if (now >= log_ns && said < 60) {
        log_ns = now + 500000000ull;
        said++;
        LOG("[coop] ragdoll: send AS %s flags %d, root in F %.2f %.2f %.2f\n", as, p.flags, p.root[0], p.root[1], p.root[2]);
    }
    sending = true, active_was = active;
}

// ---- receiver
typedef struct {
    uint64_t actor;                          // the figure's actor these nodes are for
    uint32_t id, loads;
    RgNode n[COOP_POSE_BONES];
    struct { uint64_t actor; uint32_t id; RgNode n[COOP_POSE_BONES]; } pup[COOP_ARMOR_SLOTS];
    int parent[COOP_POSE_BONES];             // list index of the nearest listed ancestor, -1 = the figure's frame
    bool parents_done;
    float w;                                 // blend weight 0..1
    float q[COOP_POSE_BONES][4], root[3];    // smoothed target
    uint32_t mask;
    bool have_target;
    uint64_t last_ns;
    float mtx_prev[12];                      // the figure's matrix the last pose was computed with
    bool have_prev;
} RgFig;
static RgFig rgf[FIGURES];

// The skeleton's bone records of the figure's model unit (0: not readable)
static uint64_t rg_skel_bones(uint64_t actor, int unit) {
    uint64_t model = LD64(actor + ACTOR_MODEL), units = in_window(model) ? LD64(model + 0x40) : 0;
    if (unit < 0 || unit > 64) return 0;
    uint64_t up = in_window(units) ? LD64(units + (uint64_t)unit * 8) : 0, u = in_window(up) ? LD64(up) : 0;
    uint64_t sp = in_window(u) ? LD64(u + 0x118) : 0, sk = in_window(sp) ? LD64(sp) : 0;
    uint64_t bones = in_window(sk) ? LD64(sk + 0x18) : 0;
    return in_window(bones) ? bones : 0;
}
static void rg_parents(RgFig *r, int f) {
    int idx[COOP_POSE_BONES], unit = -1;
    for (int i = 0; i < COOP_POSE_BONES; i++) {
        idx[i] = r->n[i].on ? (int)(int16_t)LD16(r->n[i].node + 0x62) : -1;
        if (r->n[i].on && unit < 0) unit = (int)(int16_t)LD16(r->n[i].node + 0x60);
    }
    uint64_t bones = unit >= 0 ? rg_skel_bones(r->actor, unit) : 0;
    bool good = bones != 0;
    for (int i = 0; i < COOP_POSE_BONES && good; i++) {
        r->parent[i] = -1;
        if (idx[i] < 0) continue;
        if (idx[i] > 1000 || (int)LD16(bones + (uint64_t)idx[i] * 0x50 + 0x18) != idx[i]) { good = false; break; }
        int b = (int)LD16(bones + (uint64_t)idx[i] * 0x50 + 0x1a);
        for (int steps = 0; b != 0xffff && steps < 64 && good; steps++) {
            if (b > 1000 || (int)LD16(bones + (uint64_t)b * 0x50 + 0x18) != b) { good = false; break; }
            int hit = -1;
            for (int j = 0; j < COOP_POSE_BONES; j++)
                if (idx[j] == b) hit = j;
            if (hit >= 0) { r->parent[i] = hit; break; }
            b = (int)LD16(bones + (uint64_t)b * 0x50 + 0x1a);
        }
    }
    if (!good)
        for (int i = 0; i < COOP_POSE_BONES; i++) {  // (fallback: the guessed hierarchy, skipping bones not there)
            int p = rg_parent_guess[i];
            while (p >= 0 && !r->n[p].on) p = rg_parent_guess[p];
            r->parent[i] = p;
        }
    static unsigned said;
    if (said++ < 4) LOG("[coop] ragdoll: figure %d hierarchy %s\n", f, good ? "from its skeleton" : "GUESSED: skeleton not readable");
    r->parents_done = true;
}

// The armor puppets of a figure that are ready get the same D on the same bone
static void rg_pups_apply(Cpu *c, RgFig *r, int f, uint64_t pinfo, int i, const float d[12]) {
    for (int s = 0; s < COOP_ARMOR_SLOTS; s++) {
        Pup *p = &fig[f].pup[s];
        uint64_t a = p->o.actor && p->frames >= 6 && owned_alive(&p->o, pinfo) ? p->o.actor : 0;
        uint32_t id = a ? LD32(a + PROC_ID) : 0;
        if (r->pup[s].actor != a || r->pup[s].id != id) {  // (another puppet: its list is another)
            for (int k = 0; k < COOP_POSE_BONES; k++) rg_release(&r->pup[s].n[k]);
            r->pup[s].actor = a, r->pup[s].id = id;
        }
        if (!a) continue;
        if (!rg_node_link(c, &r->pup[s].n[i], a, i)) continue;
        memcpy((void *)(uintptr_t)(r->pup[s].n[i].node + 0x68), d, 48);
    }
}
// The pose is not wanted any more: our nodes leave the lists of the actors that are still ours (they keep the node)
static void rg_unlink_all(Cpu *c, RgFig *r, int f, uint64_t pinfo) {
    int n = 0;
    bool av = r->actor && owned_alive(&fig[f].o, pinfo) && fig[f].o.actor == r->actor;
    for (int i = 0; i < COOP_POSE_BONES; i++) {
        if (r->n[i].on && av) rg_node_del(c, r->n[i].node, r->actor), n++;
        r->n[i].on = false, r->n[i].have_d = false;
    }
    for (int s = 0; s < COOP_ARMOR_SLOTS; s++) {
        bool pa = r->pup[s].actor && fig[f].pup[s].o.actor == r->pup[s].actor && owned_alive(&fig[f].pup[s].o, pinfo);
        for (int i = 0; i < COOP_POSE_BONES; i++) {
            if (r->pup[s].n[i].on && pa) rg_node_del(c, r->pup[s].n[i].node, r->pup[s].actor);
            r->pup[s].n[i].on = false, r->pup[s].n[i].have_d = false;
        }
    }
    static unsigned said;
    if (n && said++ < 40) LOG("[coop] ragdoll: figure %d is its animation again (%d bone modifiers off)\n", f, n);
}
// A gone avatar / a load: the nodes were in lists that are gone; they wait out the quarantine
static void rg_release_all(RgFig *r) {
    for (int i = 0; i < COOP_POSE_BONES; i++) rg_release(&r->n[i]);
    for (int s = 0; s < COOP_ARMOR_SLOTS; s++)
        for (int i = 0; i < COOP_POSE_BONES; i++) rg_release(&r->pup[s].n[i]);
    uint32_t loads = r->loads;
    memset(r, 0, sizeof *r);
    r->loads = loads;
}

// (receiver, net_frame, per figure, after avx_frame)
static void ragdoll_frame(Cpu *c, int f, uint64_t pinfo) {
    RgFig *r = &rgf[f];
    if (load_count != r->loads) {  // (a save load: every actor is gone, so are their lists)
        rg_release_all(r);
        r->loads = load_count;
    }
    bool live = rg_on() && !load_on && share_in_world() && fig[f].avatar && fig[f].born && net_frames - fig[f].born >= 6 &&
                owned_alive(&fig[f].o, pinfo) && avx_bmod_ok();
    if (!live) {
        if (r->actor) rg_release_all(r);
        return;
    }
    uint64_t actor = fig[f].o.actor;
    uint32_t id = LD32(actor + PROC_ID);
    if (r->actor != actor || r->id != id) {  // (a new avatar: fresh nodes)
        rg_release_all(r);
        r->actor = actor, r->id = id, r->loads = load_count;
    }
    uint64_t now = plat_now_ns();
    float dt = r->last_ns && now > r->last_ns ? (float)((now - r->last_ns) / 1e9) : 1 / 60.0f;
    if (dt > 0.1f) dt = 0.1f;
    r->last_ns = now;
    CoopPose p;
    double age = 99;
    coop_net_view(fig[f].pid);
    bool fresh = coop_net_remote_pose(&p, &age) && age < 0.5 && coop_pose_ok(&p);
    coop_net_view(-1);
    bool want = fresh && (p.flags & COOP_POSE_ACTIVE) && p.mask;
    static unsigned said;
    if (fresh && p.mask) {
        float k = dt * 20 > 1 || r->w <= 0 || !r->have_target ? 1 : dt * 20;
        for (int i = 0; i < COOP_POSE_BONES; i++) {
            if (!(p.mask >> i & 1)) continue;
            float q[4] = {p.q[i][0] / 32767.0f, p.q[i][1] / 32767.0f, p.q[i][2] / 32767.0f, p.q[i][3] / 32767.0f};
            rg_q_norm(q);
            if (!(r->mask >> i & 1) || k >= 1) memcpy(r->q[i], q, sizeof q);
            else rg_q_slerp(r->q[i], q, k, r->q[i]);
        }
        if (p.mask & 1u)
            for (int k3 = 0; k3 < 3; k3++)
                r->root[k3] = (r->mask & 1u) && k < 1 ? r->root[k3] + (p.root[k3] - r->root[k3]) * k : p.root[k3];
        r->mask = p.mask, r->have_target = true;
    }
    float w0 = r->w;
    r->w += want ? dt / RG_IN_S : -dt / RG_OUT_S;
    r->w = r->w > 1 ? 1 : r->w < 0 ? 0 : r->w;
    if (!r->have_target) r->w = 0;
    if (w0 <= 0 && r->w > 0 && said++ < 60) LOG("[coop] ragdoll: player %d tumbles: its figure takes the pose\n", fig[f].pid);
    float a_now[12];
    memcpy(a_now, (void *)(uintptr_t)(actor + ACTOR_MTX), sizeof a_now);
    if (r->w <= 0) {
        bool any_on = false;
        for (int i = 0; i < COOP_POSE_BONES; i++) any_on |= r->n[i].on;
        if (w0 > 0 || any_on) rg_unlink_all(c, r, f, pinfo);
        r->have_target = r->have_target && fresh;
        memcpy(r->mtx_prev, a_now, sizeof a_now), r->have_prev = true;
        return;
    }
    // nodes (bound once per avatar; bones the model lacks stay off)
    bool added = false;
    for (int i = 0; i < COOP_POSE_BONES; i++)
        if (!r->n[i].on && !r->n[i].failed) added |= rg_node_link(c, &r->n[i], actor, i);
    if (added || !r->parents_done) rg_parents(r, f);
    // the final pose of last frame (with our D in it)
    float W[COOP_POSE_BONES][12];
    bool have[COOP_POSE_BONES];
    for (int i = 0; i < COOP_POSE_BONES; i++) have[i] = r->n[i].on && bone_matrix(c, actor, rg_bones[i], W[i]);
    // (the root's reference: the figure's matrix those bones were computed with, i.e. last frame's)
    float ap_inv[12];
    if (!mtx_inv(r->have_prev ? r->mtx_prev : a_now, ap_inv)) return;
    int applied = 0;
    for (int i = 0; i < COOP_POSE_BONES; i++) {
        RgNode *n = &r->n[i];
        if (!n->on || !have[i] || !(r->mask >> i & 1)) continue;
        int pi = r->parent[i];
        if (pi >= 0 && (pi >= COOP_POSE_BONES || !have[pi] || !(r->mask >> pi & 1))) continue;  // (no reference: left as it is)
        float pinv[12], t1[12], chain[12], dinv[12], cinv[12];
        if (pi >= 0) { if (!mtx_inv(W[pi], pinv)) continue; }
        else memcpy(pinv, ap_inv, sizeof pinv);
        mtx_mul(pinv, W[i], t1);
        if (n->have_d && mtx_inv(n->d, dinv)) mtx_mul(t1, dinv, chain);
        else memcpy(chain, t1, sizeof chain);
        if (!mtx_inv(chain, cinv)) continue;
        float rc[9], rs[9];  // (the target relative rotation S)
        rg_r9_from_q(r->q[i], rc);
        if (pi >= 0) {
            float rp[9];
            rg_r9_from_q(r->q[pi], rp);
            rg_r9_tmul(rp, rc, rs);
        } else {
            memcpy(rs, rc, sizeof rs);  // (relative to F = the figure's frame)
        }
        float s[12] = {rs[0], rs[1], rs[2], chain[3], rs[3], rs[4], rs[5], chain[7], rs[6], rs[7], rs[8], chain[11]};
        if (i == 0 && pi < 0) s[3] = r->root[0], s[7] = r->root[1], s[11] = r->root[2];
        float d[12], dr[9], dq[4], id4[4] = {0, 0, 0, 1}, bq[4];
        mtx_mul(cinv, s, d);
        rg_r9_of(d, dr);
        avx_orthonormal(dr);
        rg_q_from_r9(dr, dq);
        rg_q_norm(dq);
        rg_q_slerp(id4, dq, r->w, bq);
        rg_r9_from_q(bq, dr);
        float dn[12] = {dr[0], dr[1], dr[2], i == 0 ? d[3] * r->w : 0, dr[3], dr[4], dr[5], i == 0 ? d[7] * r->w : 0,
                        dr[6], dr[7], dr[8], i == 0 ? d[11] * r->w : 0};
        bool fine = true;
        for (int k = 0; k < 12; k++) fine = fine && isfinite(dn[k]) && fabsf(dn[k]) < 50;
        if (!fine) continue;
        memcpy((void *)(uintptr_t)(n->node + 0x68), dn, sizeof dn);
        memcpy(n->d, dn, sizeof dn);
        n->have_d = true;
        rg_pups_apply(c, r, f, pinfo, i, dn);
        applied++;
    }
    memcpy(r->mtx_prev, a_now, sizeof a_now), r->have_prev = true;
    static uint64_t log_ns;
    if (now >= log_ns && said < 60) {
        log_ns = now + 500000000ull;
        said++;
        LOG("[coop] ragdoll: figure %d pose weight %.2f, %d bones driven (packet age %.2f s, %s)\n", f, r->w, applied, age,
            want ? "tumbling" : "ended");
    }
}

// (receiver, pups_drop: the figure's actor is gone or about to be deleted) its nodes wait out the quarantine
static void ragdoll_drop(int f) {
    rg_release_all(&rgf[f]);
}
// (rt_coop_frame: no world: every actor is gone) and (coop_reset: the game rebooted: guest memory is gone)
static void ragdoll_not_in_world(void) {
    for (int f = 0; f < FIGURES; f++) rg_release_all(&rgf[f]);
    if (coop_net_on()) coop_net_set_pose(NULL);
}
static void ragdoll_reset(void) {
    memset(rgf, 0, sizeof rgf);
    memset(rg_pool, 0, sizeof rg_pool);
    rg_pool_n = 0, rg_dev_until_ns = 0, rg_allocs = rg_reused = 0;
}
