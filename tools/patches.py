"""Per-instruction replacements applied by gen.py (guest address -> function(gen, addr) returning C code).

Each entry replaces the one instruction at that address of `main` (canonical address, 0x7000000000 + offset) with the C
the function returns; gen.py rebases the addresses in it for --dyn-base. Check the instruction word first (an assert),
so a wrong build fails here instead of patching the wrong code. Example, from LAS Recomp's widescreen: a camera's
`ldr sN, [xM, #imm]` of the 16:9 aspect literal, replaced by a call into the runtime:

    def _aspect_load(gen, a):
        w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
        assert (w & 0xffc00000) == 0xbd400000, hex(w)  # ldr s, [x, #imm]
        rt = w & 31
        return (f'{{ extern float rt_aspect_site(int); float f = rt_aspect_site(0); '
                f'c->v[{rt}] = 0; memcpy(&c->v[{rt}], &f, 4); }}  /* {a:#x}: ldr s{rt}, =16/9 */')

    PATCHES[0x7000xxxxxx] = _aspect_load

BOTW v1.0.0 (the code addresses are that build's; docs/BOTW-PORT.md):
- 0x70010c1aa0: act::ClusteredRenderer's teardown (f_70010c1a04) calls the virtual destroy of its display-list heap
  at this+0xc60 without a null check. Its setup (f_70010c084c) sets the "created" flag even when that 7 MB heap
  could not be made - here OpenWorldStage runs ~13 MB short and it never is - so a reload (dying, loading a save)
  crashed. A null heap now skips the destroy (the field and the flag are cleared as before).
"""
import struct

PATCHES = {}      # v1.0.0 (main build 2094f152...)
PATCHES_160 = {}  # v1.6.0 (main build 8e9978d5...): the same fixes at that build's addresses
PATCHES_182 = {}  # v1.8.2 (main build de0b6ac4...)
PATCHES_190 = {}  # v1.9.0 (main build cd57b23f...)
BUILD_1_0_0 = '2094f152836683a3632c6153fd84ab80'
BUILD_1_6_0 = '8e9978d50bdd20b4c8395a106c27ffde'
BUILD_1_8_2 = 'de0b6ac4efc1dda7f80f6d7598ec7a7d'
BUILD_1_9_0 = 'cd57b23fa4bbad65803d9788c01821ee'


def _clustered_dl_heap_null(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0xf9400008, hex(w)  # ldr x8, [x0]
    return ('if (c->x[0] == 0) { c->x[21] = c->x[20] + 0xc60ull; goto L_70010c1ad8; }  /* (tools/patches.py) */ '
            '{ uint64_t ea = c->x[0] + 0x0ull; uint64_t v = LD64(ea); c->x[8] = (uint64_t)(v); }')


PATCHES[0x70010c1aa0] = _clustered_dl_heap_null


# - 0x7000c4f4d4: sead's frame loop (f_7000c4f430) picks the present interval from the last frame's duration
#   (this+0x240, ticks): floor(vsyncs) + 1, or + 2 past a 0.9 fraction, never under 2. A frame over ~1.9 vsyncs takes it
#   to 20 fps (interval 3), where our GPU's clocks settle low and it stays. The menu's fixed frame rate (Video: Frame
#   rate 30 / 60) caps the duration read here (rt_frame_ticks), so the game itself keeps 2 - its state matches what is
#   presented; a frame that doesn't fit plays slightly slower. Auto: the game's own choice.
def _frame_ticks(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0xf9412269, hex(w)  # ldr x9, [x19, #0x240]
    return ('{ extern int64_t rt_frame_ticks(int64_t); uint64_t ea = c->x[19] + 0x240ull; '
            'c->x[9] = (uint64_t)rt_frame_ticks((int64_t)LD64(ea)); }  /* (tools/patches.py) */')


PATCHES[0x7000c4f4d4] = _frame_ticks


# v1.6.0 (found by the same code: the instructions around each 1.0.0 site; its structs moved by a few bytes)
# - 0x7001861440: act::ClusteredRenderer's teardown - here without the "created" check of 1.0.0: it reads the
#   display-list heap at this+0xbf0 and calls its virtual destroy unconditionally; a null heap now goes on to the
#   flags' update (w8 = this+0xc9c, as the destroy's two paths load it) and the field's clearing at 0x7001861470.
def _clustered_dl_heap_null_160(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0xf9400008, hex(w)  # ldr x8, [x0]
    return ('if (c->x[0] == 0) { uint64_t ea = c->x[20] + 0xc9cull; c->x[8] = (uint64_t)(uint32_t)LD32(ea); '
            'goto L_7001861470; }  /* (tools/patches.py) */ '
            '{ uint64_t ea = c->x[0] + 0x0ull; uint64_t v = LD64(ea); c->x[8] = (uint64_t)(v); }')


PATCHES_160[0x7001861440] = _clustered_dl_heap_null_160


# - 0x700161495c: sead's frame loop, the last frame's duration at this+0x248 (1.0.0: +0x240, into x9)
def _frame_ticks_160(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0xf9412668, hex(w)  # ldr x8, [x19, #0x248]
    return ('{ extern int64_t rt_frame_ticks(int64_t); uint64_t ea = c->x[19] + 0x248ull; '
            'c->x[8] = (uint64_t)rt_frame_ticks((int64_t)LD64(ea)); }  /* (tools/patches.py) */')


PATCHES_160[0x700161495c] = _frame_ticks_160


# v1.8.2, frame rate (runtime/hle/framepace.c; SavageWindRecomp's patches, MIT): the runtime paces the frames at the
# present and sets the game's clock. The frame loop's vsync wait (sead framework, 0x7000d811fc; only the first frames
# after start-up come here) is skipped (the game's own runs with LARECOMP_FRAMEPACE=0). ksys::VFR::updateInterval
# (x19 = VFR) has just set the interval ratio the game's time step comes from: the runtime puts the frame's real length
# there, before the time multipliers and the deltas are worked out from it.
def _frame_wait_182(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0xa9bd7bfd, hex(w)  # stp x29, x30, [sp, #-0x30]!
    return ('{ extern int rt_frame_wait(void); if (rt_frame_wait()) return; '
            'uint64_t ea = c->sp - 0x30; ST64(ea, c->x[29]); ST64(ea + 8, c->x[30]); c->sp = ea; }'
            f'  /* {a:#x}: stp x29, x30, [sp, #-0x30]! (frame wait; tools/patches.py) */')


def _vfr_ratio_182(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0xb9407a68, hex(w)  # ldr w8, [x19, #0x78]
    return ('{ extern void rt_vfr_update(uint64_t); rt_vfr_update(c->x[19]); c->x[8] = LD32(c->x[19] + 0x78); }'
            f'  /* {a:#x}: ldr w8, [x19, #0x78] (VFR: interval ratio; tools/patches.py) */')


# sead::PerspectiveProjection::doUpdateMatrix (x0 = the projection; the vtable at 0x7001ba4438, entry 11): before it
# reads near, far, tan and aspect, the runtime widens a 16:9 aspect to the output's shape (runtime/hle/widescreen.c
# rt_persp_update: the main camera, whose aspect the game sets back to 16:9 before each rebuild).
def _persp_matrix_182(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0xbd409800, hex(w)  # ldr s0, [x0, #0x98]
    return ('{ extern void rt_persp_update(uint64_t); rt_persp_update(c->x[0]); c->v[0] = LD32(c->x[0] + 0x98); }'
            f'  /* {a:#x}: ldr s0, [x0, #0x98] (projection matrix: widescreen; tools/patches.py) */')


# sead::PerspectiveProjection::getAspect (vtable entry 7): the widened aspect too (runtime/hle/widescreen.c
# rt_persp_aspect), so the code asking for it agrees with the matrix.
def _persp_get_aspect_182(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0xbd40b000, hex(w)  # ldr s0, [x0, #0xb0]
    return ('{ extern uint32_t rt_persp_aspect(uint64_t); c->v[0] = rt_persp_aspect(c->x[0]); }'
            f'  /* {a:#x}: ldr s0, [x0, #0xb0] (projection aspect: widescreen; tools/patches.py) */')


# View-frustum builder (1.8.2 f_7000e7d004 at 0x7000e7d0b4, 1.9.0 f_7000f90cf4 at 0x7000f90da4; shadow cascades
# and culling): after virtual getFovy() returns into s0, substitute the Vert+ effective fovy matching the widened
# mFovyTan without mutating mAngle (+0xa0), so camera blends reading getFovy() cannot creep while shadow cascades
# cover the taller narrow-screen frustum.
def _frustum_fovy_182(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0x1e20400a, hex(w)  # fmov s10, s0
    return ('{ extern uint32_t rt_persp_fovy(uint64_t, uint32_t); '
            'c->v[10] = rt_persp_fovy(c->x[0], (uint32_t)c->v[0]); }'
            f'  /* {a:#x}: fmov s10, s0 (frustum fovy: widescreen; tools/patches.py) */')


PATCHES_182[0x7000d811fc] = _frame_wait_182
PATCHES_182[0x70014092f4] = _vfr_ratio_182
PATCHES_182[0x7000da13f4] = _persp_matrix_182
PATCHES_182[0x7000da13d8] = _persp_get_aspect_182
PATCHES_182[0x7000e7d0b4] = _frustum_fovy_182

# v1.9.0: the same code at other addresses (tools/port_addrs.py, from 1.8.2's; the words checked as above)
PATCHES_190[0x7000e9487c] = _frame_wait_182
PATCHES_190[0x700151d494] = _vfr_ratio_182
PATCHES_190[0x7000eb4a44] = _persp_matrix_182
PATCHES_190[0x7000eb4a28] = _persp_get_aspect_182
PATCHES_190[0x7000f90da4] = _frustum_fovy_182


# v1.6.0: the same hooks at that build's addresses, found by hand (tools/port_addrs.py finds nothing there: its code is
# laid out differently and its globals are reached by other instructions). Each word is checked, and each address is a
# site of the same shape as the 1.8.2 one above; the aspect sites also match Peanuts Native's 1.6.0 table (its
# game.tsv: the getter, main + 0x1271870, word 00b040bd).
# - The vsync wait (0x700124f1c0..: sead's frame loop wait, a larger function than 1.8.2's with two paths): both paths
#   open with `add xN, x19, #0x1e0` (the event the wait blocks on) and go on to the interval test and the loop. When the
#   runtime paces the frames (rt_frame_wait) each goes where its own "no wait needed" case goes: 0x700124f30c for the
#   path without the frame loop's lock, 0x700124f2e0 for the one under it (the lock's release is there).
def _frame_wait_160(target, word):
    def patch(gen, a):
        w = _w(gen, a)
        assert w == word, hex(w)  # add x20, x19, #0x1e0 / add x21, x19, #0x1e0
        rd = w & 31
        return (f'{{ extern int rt_frame_wait(void); if (rt_frame_wait()) goto L_{target:x}; '
                f'c->x[{rd}] = c->x[19] + 0x1e0ull; }}'
                f'  /* {a:#x}: add x{rd}, x19, #0x1e0 (frame wait; tools/patches.py) */')
    return patch


# ksys::VFR::updateInterval, inlined in the one function (x0 = VFR): after it sets the interval ratio (+ 0x3c) the
# runtime puts the frame's real length there (rt_vfr_update). Here the ratio is also in s1 for the first pass of the
# loop that follows (the later passes read it again from + 0x3c), so s1 is loaded again.
def _vfr_ratio_160(gen, a):
    assert _w(gen, a) == 0xb9407808, hex(_w(gen, a))  # ldr w8, [x0, #0x78]
    return ('{ extern void rt_vfr_update(uint64_t); rt_vfr_update(c->x[0]); c->v[1] = LD32(c->x[0] + 0x3c); '
            'c->x[8] = (uint64_t)(uint32_t)LD32(c->x[0] + 0x78); }'
            f'  /* {a:#x}: ldr w8, [x0, #0x78] (VFR: interval ratio; tools/patches.py) */')


# sead::PerspectiveProjection::doUpdateMatrix (vtable entry 11, here with its first read in s1) and getAspect (entry 7)
def _persp_matrix_160(gen, a):
    assert _w(gen, a) == 0xbd409801, hex(_w(gen, a))  # ldr s1, [x0, #0x98]
    return ('{ extern void rt_persp_update(uint64_t); rt_persp_update(c->x[0]); c->v[1] = LD32(c->x[0] + 0x98); }'
            f'  /* {a:#x}: ldr s1, [x0, #0x98] (projection matrix: widescreen; tools/patches.py) */')


# The view-frustum builder (shadow cascades and culling; _frustum_fovy_182 above, #839): the same calls of the projection's
# getNear, getFar, getFovy and getOffset (vtable + 0x20 to + 0x38) in a row, its getFovy() result kept with a vector
# move here. x0 is still the projection (set for the call that follows).
def _frustum_fovy_160(gen, a):
    assert _w(gen, a) == 0x4ea01c0a, hex(_w(gen, a))  # mov v10.16b, v0.16b
    return ('{ extern uint32_t rt_persp_fovy(uint64_t, uint32_t); '
            'c->v[10] = rt_persp_fovy(c->x[0], (uint32_t)c->v[0]); }'
            f'  /* {a:#x}: mov v10.16b, v0.16b (frustum fovy: widescreen; tools/patches.py) */')


PATCHES_160[0x700124f20c] = _frame_wait_160(0x700124f30c, 0x91078274)
PATCHES_160[0x700124f278] = _frame_wait_160(0x700124f2e0, 0x91078275)
PATCHES_160[0x7001c01224] = _vfr_ratio_160
PATCHES_160[0x70012718b0] = _persp_matrix_160
PATCHES_160[0x7001271870] = _persp_get_aspect_182  # (the same getter: ldr s0, [x0, #0xb0])
PATCHES_160[0x700139c8d0] = _frustum_fovy_160


# A stale actor (SavageWindRecomp's, MIT: Revivedx bc6031e, 3fd31e5 and d13afb5, its #391 #393 #766 #1011 #1130): the
# game's target manager (the Sheikah Slate's magnesis and camera targets) keeps a pointer to an actor that is already
# gone. The helper that asks an actor for its link (1.9.0 0x700120bc40: actor + 0x570, then + 0x88) got a freed pointer -
# here #415 #596, "accessing 0x...3f800570 in the game's code" at main+120bc44: two floats 1.0 where the actor was, plus
# 0x570 - and one inline copy of it (1.9.0 0x7000dea400, the camera target) an actor whose + 0x570 is null (accessing
# 0x88). The same two loads sit in a second copy of the helper, in the actor's kind and in four checks of an actor's
# flag by name, and an AI message goes to a link whose actor is null. All of them now treat such an actor as none.
# The check is the runtime's rt_actor_link_valid (hle/framepace.c, SavageWind's): the actor, its link (+ 0x570) and the
# link's + 0x88 each 8-aligned and inside the game's heap. Not only outside the guest window: #401's 0.5.0 crash had a
# link inside it - into the game's code - whose + 0x88 was two instructions (aa1f03e0d65f03c0).
# The sites are found by their words (SavageWind's tools/game_sites.py patterns, each unique in 1.9.0 and in 1.8.2:
# docs/ANALISE-PORTS-2026-11-29.md); runtime/native.c has the same fixes for Native mode.


def _w(gen, a):
    return struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]


def _imm19(a, w):  # the target of a cbz / cbnz / b.cond at a
    return a + (((w >> 5) & 0x7ffff) - (1 << 19 if w >> 23 & 1 else 0)) * 4


def _stale_actor_cbz(gen, a, clear_x0):
    w = _w(gen, a)
    assert w & 0xff00001f == 0xb4000000, hex(w)  # cbz x0, <none>
    assert _w(gen, a + 4) == 0xf942b808, hex(_w(gen, a + 4))  # ldr x8, [x0, #0x570]
    target = _imm19(a, w)
    clear = 'c->x[0] = 0; ' if clear_x0 else ''
    return ('{ extern int rt_actor_link_valid(uint64_t); '
            f'if (!c->x[0]) goto L_{target:x}; '
            f'if (!rt_actor_link_valid(c->x[0])) {{ {clear}goto L_{target:x}; }} }}'
            f'  /* {a:#x}: cbz x0 (a stale actor: none; tools/patches.py) */')


def _stale_actor_helper(gen, a):  # (answers 0: the cbz's target is the ret)
    return _stale_actor_cbz(gen, a, True)


def _stale_actor_kind(gen, a):  # (the cbz's target answers for no actor itself)
    return _stale_actor_cbz(gen, a, False)


def _stale_target_exit(gen, a):  # the epilogue of "no target": the fall-through of the cbnz x19 that jumps to this code
    for b in range(a - 4, a - 0x80, -4):
        if _w(gen, b) & 0xff00001f == 0xb5000013:  # cbnz x19
            return b + 4
    raise AssertionError('stale actor target: no cbnz x19 above %#x' % a)


def _stale_flag_false(gen, a):  # the nearest `mov w0, wzr; b <epilogue>` of the function: its "no such flag"
    for d in sorted(range(-0x80, 0x84, 4), key=abs):
        b = a + d
        if _w(gen, b) == 0x2a1f03e0 and _w(gen, b + 4) & 0xfc000000 == 0x14000000:  # mov w0, wzr; b
            return b
    raise AssertionError('stale actor flag: no "mov w0, wzr; b" near %#x' % a)


def _stale_link_load(exit_at, a, what):
    return ('{ extern int rt_actor_link_valid(uint64_t); '
            f'if (!rt_actor_link_valid(c->x[19])) goto L_{exit_at:x}; '
            'c->x[8] = LD64(c->x[19] + 0x570ull); }'
            f'  /* {a:#x}: ldr x8, [x19, #0x570] (a stale {what}: none; tools/patches.py) */')


def _stale_actor_target(gen, a):
    assert _w(gen, a) == 0xf942ba68, hex(_w(gen, a))  # ldr x8, [x19, #0x570]
    return _stale_link_load(_stale_target_exit(gen, a), a, 'camera target')


def _stale_actor_flag(gen, a):
    assert _w(gen, a) == 0xf942ba68, hex(_w(gen, a))  # ldr x8, [x19, #0x570]
    return _stale_link_load(_stale_flag_false(gen, a), a, "actor's flag")


def _stale_actor_ai_msg(gen, a):  # an AI message to a link whose actor is null: not sent (the function's false)
    assert _w(gen, a) == 0xf942f834, hex(_w(gen, a))  # ldr x20, [x1, #0x5f0]
    assert _w(gen, a + 4) == 0x3900501f, hex(_w(gen, a + 4))  # strb wzr, [x0, #0x14]
    w = _w(gen, a + 0xc)
    assert w & 0xff00001f == 0xb4000015, hex(w)  # cbz x21, <false>
    return (f'{{ if (!c->x[1]) {{ ST8(c->x[0] + 0x14ull, 0); goto L_{_imm19(a + 0xc, w):x}; }} '
            'c->x[20] = LD64(c->x[1] + 0x5f0ull); }'
            f'  /* {a:#x}: ldr x20, [x1, #0x5f0] (an AI message to no actor: none; tools/patches.py) */')


STALE_ACTOR_SITES = {  # name: (1.9.0, 1.8.2) - runtime/native.c has the same table
    'helper': (0x700120bc40, 0x70010f7eb0, _stale_actor_helper),
    'helper2': (0x700120c740, 0x70010f89b0, _stale_actor_helper),
    'kind': (0x700120ccdc, 0x70010f8f4c, _stale_actor_kind),
    'target': (0x7000dea400, 0x7000cd7160, _stale_actor_target),
    'flag': (0x700120c780, 0x70010f89f0, _stale_actor_flag),
    'flag2': (0x700120c7f0, 0x70010f8a60, _stale_actor_flag),
    'flag3': (0x700120c80c, 0x70010f8a7c, _stale_actor_flag),
    'flag4': (0x700120c830, 0x70010f8aa0, _stale_actor_flag),
    'ai_msg': (0x7000bbb670, 0x7000aa8160, _stale_actor_ai_msg),
}
for _a190, _a182, _f in STALE_ACTOR_SITES.values():
    PATCHES_190[_a190] = _f
    PATCHES_182[_a182] = _f


# The touch controls' direct camera (runtime/hle/touch_cam.c; SavageWindRecomp's mouse camera, MIT: its tools/patches.py
# _cam_*, its sites found by its tools/game_sites.py patterns, each unique in 1.9.0 and in 1.8.2). Every camera action
# reads the right stick through one function; while a finger has the camera the runtime answers it (rt_cam_stick: the
# finger's degrees in the frame over the frame's length, linear, not clamped). The chase-like cameras square the pitch
# part once more, which the runtime leaves out for the finger (rt_cam_pitch); the bow's and a held item's scale it
# differently from the yaw (rt_cam_pitch_scale). The game's Camera X-axis / Y-axis options (Inverted) turn the stick
# around on the way, so the runtime is told them where the cameras' controller tests them (rt_cam_reverse), and the Camera
# speed option where the cameras take it, at its function's end (rt_cam_speed: taken out of the finger's turn).
# runtime/native.c has the same sites for Native mode.
def _cam_stick(gen, a):
    assert _w(gen, a) == 0xd100c3ff, hex(_w(gen, a))  # sub sp, sp, #0x30
    return ('{ extern int rt_cam_stick(uint64_t); if (rt_cam_stick(c->x[0])) return; c->sp -= 0x30; }'
            f'  /* {a:#x}: sub sp, sp, #0x30 (camera stick input; tools/patches.py) */')


def _cam_speed(gen, a):
    assert _w(gen, a) == 0x9100c3ff and _w(gen, a + 4) == 0xd65f03c0, hex(_w(gen, a))  # add sp, sp, #0x30; ret
    return ('{ extern void rt_cam_speed(float); uint32_t u = (uint32_t)c->v[0]; float s; memcpy(&s, &u, 4); '
            'rt_cam_speed(s); c->sp += 0x30; }'
            f'  /* {a:#x}: add sp, sp, #0x30 (camera speed option, s0; tools/patches.py) */')


def _cam_pitch(gen, a):  # the pitch part squared with its sign: s1 or s3, by s0's sign
    assert _w(gen, a) == 0x1e208803 and _w(gen, a - 4) == 0x1e200801, hex(_w(gen, a))  # fnmul s3, s0, s0; fmul s1, s0, s0
    return ('{ extern int rt_cam_pitch(float *); uint32_t u = (uint32_t)c->v[0]; float y; memcpy(&y, &u, 4); '
            'if (rt_cam_pitch(&y)) { memcpy(&u, &y, 4); c->v[1] = c->v[3] = u; } '
            'else { y = -(y * y); memcpy(&u, &y, 4); c->v[3] = u; } }'
            f'  /* {a:#x}: fnmul s3, s0, s0 (camera pitch; tools/patches.py) */')


def _cam_pitch_aim(gen, a):  # latStickScale through the pointer just loaded; lngStickScale's pointer is the next one
    assert _w(gen, a) == 0xbd400101, hex(_w(gen, a))  # ldr s1, [x8]
    w = next(_w(gen, a - 4 * i) for i in range(1, 5) if _w(gen, a - 4 * i) & 0xffc003ff == 0xf9400268)  # ldr x8, [x19, #n]
    lng = ((w >> 10) & 0xfff) * 8 + 8
    return ('{ extern uint32_t rt_cam_pitch_scale(uint32_t, uint32_t); '
            f'c->v[1] = rt_cam_pitch_scale(LD32(c->x[8]), LD32(LD64(c->x[19] + {lng:#x}ull))); }}'
            f'  /* {a:#x}: ldr s1, [x8] (camera: latStickScale; tools/patches.py) */')


def _cam_reverse(axis):
    def patch(gen, a):
        w = _w(gen, a)
        assert w == 0x36000080 and _w(gen, a - 4) >> 26 == 0x25, hex(w)  # bl <the option's getter>; tbz w0, #0, +16
        return (f'{{ extern void rt_cam_reverse(int, int); rt_cam_reverse({axis}, (int)(c->x[0] & 1)); '
                f'if (!(c->x[0] & 1)) goto L_{a + 16:x}; }}'
                f'  /* {a:#x}: tbz w0, #0 (camera {"XY"[axis]}-axis option; tools/patches.py) */')
    return patch


CAMERA_SITES = {  # name: (1.9.0, 1.8.2) - runtime/native.c has the same table
    'stick': (0x7000d57fe0, 0x7000c44d10, _cam_stick),
    'speed': (0x7000d59cc4, 0x7000c469f4, _cam_speed),
    'pitch_chase': (0x7000bf5334, 0x7000ae1c84, _cam_pitch),
    'pitch_surf': (0x7000c1a52c, 0x7000b06e7c, _cam_pitch),
    'pitch_wakeboard': (0x7000c22104, 0x7000b0ea54, _cam_pitch),
    'pitch_aim': (0x7000bf0bfc, 0x7000add54c, _cam_pitch_aim),
    'pitch_item': (0x7000bf2c0c, 0x7000adf55c, _cam_pitch_aim),
    'reverse_x': (0x7000d17028, 0x7000c03d98, _cam_reverse(0)),
    'reverse_y': (0x7000d17040, 0x7000c03db0, _cam_reverse(1)),
}
for _a190, _a182, _f in CAMERA_SITES.values():
    PATCHES_190[_a190] = _f
    PATCHES_182[_a182] = _f


# BOTW's streaming Yaz0 decoder (runtime/hle/yaz0.c rt_yaz0, SavageWindRecomp's, MIT; x0 its state, x1/w2 the input
# chunk) in native code: the generated loop decoded ~200 MB/s on a POCO F7 Ultra, the C one 1.1-1.7 GB/s. rt_yaz0
# declines the first call of a stream (the one that reads its header), and the game's code runs then. The return
# instruction checks the native result against the game's code with LARECOMP_YAZ0=2. Recompiled mode only: Native mode
# runs the game's own decoder. The function is the same in 1.9.0 and 1.8.2 (SavageWind's tools/game_sites.py patterns).
def _yaz0_stream(gen, a):
    assert _w(gen, a) == 0xa9bd7bfd, hex(_w(gen, a))  # stp x29, x30, [sp, #-0x30]!
    return ('{ extern int rt_yaz0(Cpu *); if (rt_yaz0(c)) return; '
            'uint64_t ea = c->sp - 0x30; ST64(ea, c->x[29]); ST64(ea + 8, c->x[30]); c->sp = ea; }'
            f'  /* {a:#x}: stp x29, x30, [sp, #-0x30]! (Yaz0 stream decoder; tools/patches.py) */')


def _yaz0_stream_ret(gen, a):
    assert _w(gen, a) == 0xd65f03c0, hex(_w(gen, a))  # ret
    return '{ extern void rt_yaz0_done(Cpu *); rt_yaz0_done(c); return; }' + f'  /* {a:#x}: ret (Yaz0 stream decoder) */'


PATCHES_190[0x700131d674] = _yaz0_stream
PATCHES_190[0x700131d7e8] = _yaz0_stream_ret
PATCHES_182[0x7001209804] = _yaz0_stream
PATCHES_182[0x7001209978] = _yaz0_stream_ret


# The game's job queue: at the back-edge of its lock loop (`cbz w14, <the lock pass>`), the two workers wait for the
# main thread's item without the lock (runtime/hle/jobq.c rt_jobq_pass; runtime/native.c has the same sites)
def _jobq_wait(gen, a):
    w = _w(gen, a)
    assert w == 0x34fffb6e, hex(w)  # cbz w14, -0x94
    off = (w >> 5) & 0x7ffff
    to = a + ((off - (1 << 19) if off & (1 << 18) else off) << 2)
    return (f'{{ extern void rt_jobq_pass(Cpu *); rt_jobq_pass(c); if ((uint32_t)c->x[14] == 0) goto L_{to:x}; }}'
            f'  /* {a:#x}: cbz w14 (job queue: the workers wait without the lock; tools/patches.py) */')


PATCHES_190[0x7000ef63e8] = _jobq_wait
PATCHES_182[0x7000de2d98] = _jobq_wait


# The game's code above 30 fps (runtime/hle/framepace.c, "the game's code above 30 fps"; SavageWindRecomp's, MIT:
# its tools/patches.py and its tools/game_sites.py patterns, each unique in 1.9.0 and in 1.8.2 - 1.8.2's demo move
# by a longer pattern of the same code). Each replaces one instruction with a call that scales a per-update step to the
# frame's length (rt_frame_ratio there: 1 at 30 fps, where every one gives the game's own value). runtime/native.c has
# the same sites for Native mode. 1.6.0: not found by these patterns (its code is laid out differently) and its frame
# pacing is off unless asked for.
def _f32(reg):  # a float view of the low 32 bits of v<reg>
    return f'({{ union {{ uint32_t u; float f; }} g_ = {{ .u = (uint32_t)c->v[{reg}] }}; g_.f; }})'


def _set_f32(reg, expr):
    return f'{{ union {{ uint32_t u; float f; }} t_ = {{ .f = ({expr}) }}; c->v[{reg}] = t_.u; }}'


def _arrow_gravity(gen, a):  # an arrow's gravity in its fall, added once per update (#144)
    assert _w(gen, a) == 0xbd410a81, hex(_w(gen, a))  # ldr s1, [x20, #0x108]
    return ('{ extern float rt_arrow_gravity(uint64_t, float); '
            'union { uint32_t u; float f; } g = { .u = (uint32_t)LD32(c->x[20] + 0x108ull) }; '
            + _set_f32(1, 'rt_arrow_gravity(c->x[20], g.f)') + ' }'
            f'  /* {a:#x}: ldr s1, [x20, #0x108] (arrow gravity; tools/patches.py) */')


def _glide(word, fn, op):  # the paraglider's OverSpeedDec, taken off (fsub) or added (fadd) once per update
    def patch(gen, a):
        assert _w(gen, a) == word, hex(_w(gen, a))  # fsub / fadd s0, s0, s1
        return (f'{{ extern float {fn}(float, float); ' + _set_f32(0, f'{fn}({_f32(0)}, {_f32(1)})') + ' }'
                f'  /* {a:#x}: {op} s0, s0, s1 (glide OverSpeedDec; tools/patches.py) */')
    return patch


def _surf_contact(gen, a):  # shield surfing: the surf controller's contact flags (#305)
    assert _w(gen, a) == 0x3941d2a8, hex(_w(gen, a))  # ldrb w8, [x21, #0x74]
    return ('{ extern void rt_surf_contact(uint64_t, unsigned); '
            'c->x[8] = LD8(c->x[21] + 0x74ull); rt_surf_contact(c->x[21], (unsigned)c->x[8]); }'
            f'  /* {a:#x}: ldrb w8, [x21, #0x74] (surf contact; tools/patches.py) */')


def _surf_boost_remove(gen, a):  # ... the takeoff's boost taken off again (kept while the takeoff is protected)
    assert _w(gen, a) == 0x1e203820, hex(_w(gen, a))  # fsub s0, s1, s0
    return ('{ extern int rt_surf_takeoff_pending(uint64_t); '
            'if (rt_surf_takeoff_pending(c->x[21])) c->v[0] = (uint32_t)c->v[1]; '
            'else ' + _set_f32(0, f'{_f32(1)} - {_f32(0)}') + ' }'
            f'  /* {a:#x}: fsub s0, s1, s0 (surf boost; tools/patches.py) */')


def _surf_jump_request(gen, a):  # ... and the jump's request
    w = _w(gen, a)
    assert w & 0xfff8001f == 0x36000000, hex(w)  # tbz w0, #0, <no jump>
    target = a + ((((w >> 5) & 0x3fff) ^ 0x2000) - 0x2000) * 4
    return ('{ extern int rt_surf_jump_request(uint64_t); '
            f'if (!(c->x[0] & 1) || !rt_surf_jump_request(c->x[19])) goto L_{target:x}; }}'
            f'  /* {a:#x}: tbz w0, #0 (surf jump; tools/patches.py) */')


def _solver_steps(gen, a):  # the physics step's solver microsteps: delta frame x 6 (#161)
    assert _w(gen, a) == 0x1e220822, hex(_w(gen, a))  # fmul s2, s1, s2
    return ('{ extern float rt_solver_steps(float, float); ' + _set_f32(2, f'rt_solver_steps({_f32(1)}, {_f32(2)})') + ' }'
            f'  /* {a:#x}: fmul s2, s1, s2 (solver microsteps; tools/patches.py) */')


def _kf_angle(gen, a):  # a keyframed body's turn left: the call to hkQuaternion::getAngle (#209)
    assert _w(gen, a) >> 26 == 0x25, hex(_w(gen, a))  # bl getAngle
    return ('{ extern float rt_kf_angle(uint64_t); ' + _set_f32(0, 'rt_kf_angle(c->x[0])') + ' }'
            f'  /* {a:#x}: bl hkQuaternion::getAngle (keyframed body turn; tools/patches.py) */')


def _demo_move_arrive(gen, a):  # a player demo move: arrived within a frame of walking (#364)
    assert _w(gen, a) == 0x1e292100, hex(_w(gen, a))  # fcmp s8, s9
    return ('{ extern float rt_demo_move_arrive(float, float); '
            f'float l_ = {_f32(8)}, r_ = rt_demo_move_arrive({_f32(9)}, {_f32(0)}); '
            'c->nzcv = l_ == r_ ? 0x60000000ull : l_ < r_ ? 0x80000000ull : l_ > r_ ? 0x20000000ull : 0x30000000ull; }'
            f'  /* {a:#x}: fcmp s8, s9 (player demo move arrival; tools/patches.py) */')


def _rail_point_radius(gen, a):  # a player rail move: the radius its point moves on within (#364)
    assert _w(gen, a) == 0xbd60f100, hex(_w(gen, a))  # ldr s0, [x8, #0x20f0]
    return ('{ extern float rt_rail_point_radius(float); '
            'union { uint32_t u; float f; } r = { .u = (uint32_t)LD32(c->x[8] + 0x20f0ull) }; '
            + _set_f32(0, 'rt_rail_point_radius(r.f)') + ' }'
            f'  /* {a:#x}: ldr s0, [x8, #0x20f0] (rail point radius; tools/patches.py) */')


def _cbnz_w9(gen, a):
    w = _w(gen, a)
    assert w & 0xff00001f == 0x35000009, hex(w)  # cbnz w9, <target>
    return _imm19(a, w)


def _phys_tick(gen, a):  # Havok's world step: its deactivation counter (#398)
    assert _w(gen, a) == 0x394fbd0a, hex(_w(gen, a))  # ldrb w10, [x8, #0x3ef]
    skip = _cbnz_w9(gen, a + 0x3c)  # (past the update: the counter wraps every 16 steps)
    return ('{ extern int rt_phys_tick(uint64_t); '
            f'if (!rt_phys_tick(c->x[8])) goto L_{skip:x}; c->x[10] = LD8(c->x[8] + 0x3efull); }}'
            f'  /* {a:#x}: ldrb w10, [x8, #0x3ef] (world step: deactivation counter; tools/patches.py) */')


def _phys_motion_info(gen, a):  # (the body's check: its counter's register, the skip, where its solver info is)
    w = _w(gen, a)
    assert w & 0xfffffc1f == 0x39403408, hex(w)  # ldrb w8, [x<motion>, #0xd]
    info = _w(gen, a + 0xc0)  # the function's own load of the solver info for the check: ldur / ldr x13, [xn, #off]
    if info & 0xffe00c1f == 0xf840000d:
        base, off = (info >> 5) & 31, (((info >> 12) & 0x1ff) ^ 0x100) - 0x100
    else:
        assert info & 0xffc0001f == 0xf940000d, hex(info)
        base, off = (info >> 5) & 31, ((info >> 10) & 0xfff) * 8
    return (w >> 5) & 31, _cbnz_w9(gen, a + 0x10), base, off


def _phys_motion_tick(gen, a):  # a body's deactivation check counter
    motion, skip, base, off = _phys_motion_info(gen, a)
    reg = 'c->sp' if base == 31 else f'c->x[{base}]'
    return ('{ extern int rt_phys_ticked(uint64_t); '
            f'if (!rt_phys_ticked(LD64({reg} + ({off}ll)))) goto L_{skip:x}; c->x[8] = LD8(c->x[{motion}] + 0xdull); }}'
            f'  /* {a:#x}: ldrb w8, [x{motion}, #0xd] (body: deactivation check counter; tools/patches.py) */')


def _snd_frame_floor(gen, a):  # the sound system's frame: the delta frame, at least 0.5 (#145)
    assert _w(gen, a) == 0x1e2c1001, hex(_w(gen, a))  # fmov s1, #0.5
    return ('{ extern float rt_snd_frame_floor(void); ' + _set_f32(1, 'rt_snd_frame_floor()') + ' }'
            f'  /* {a:#x}: fmov s1, #0.5 (sound frame floor; tools/patches.py) */')


def _gui_speed(gen, a):  # the GUI speed: the frame interval x 0.5
    assert _w(gen, a) == 0xbd0b2100, hex(_w(gen, a))  # str s0, [x8, #0xb20]
    return (f'{{ extern float rt_gui_speed(float); union {{ uint32_t u; float f; }} s_ = {{ .f = rt_gui_speed({_f32(0)}) }}; '
            'ST32(c->x[8] + 0xb20ull, s_.u); }'
            f'  /* {a:#x}: str s0, [x8, #0xb20] (GUI speed; tools/patches.py) */')


# MainShortCut's HoldShortCutBg (the quick menus' backdrop) corrects its P_Capture_00 alpha only at animation frame 1.0;
# with the GUI speed above a frame can be fractional and skip 1.0, and the backdrop flashed black (SavageWind's #173).
# The correction runs once the animation has started.
def _quick_menu_capture_alpha(gen, a):
    w = _w(gen, a)
    assert w & 0xff00001f == 0x54000001, hex(w)  # b.ne <skip the correction>
    assert _w(gen, a - 4) == 0x1e212000 and _w(gen, a - 8) == 0x1e2e1001  # fmov s1, #1.0; fcmp s0, s1
    return (f'{{ if (!({_f32(0)} > 0.0f)) goto L_{_imm19(a, w):x}; }}'
            f'  /* {a:#x}: b.ne (quick menu backdrop alpha once its animation started; tools/patches.py) */')


HIGH_FPS_SITES = {  # name: (1.9.0, 1.8.2) - runtime/native.c has the same table
    'arrow_fall_gravity': (0x70005ee734, 0x70004db204, _arrow_gravity),
    'glide_dec_181c': (0x7000c866f0, 0x7000b72fe0, _glide(0x1e213800, 'rt_glide_overspeed_dec', 'fsub')),
    'glide_dec_1824': (0x7000c867b4, 0x7000b730a4, _glide(0x1e213800, 'rt_glide_overspeed_dec', 'fsub')),
    'glide_add_181c': (0x7000c86718, 0x7000b73008, _glide(0x1e212800, 'rt_glide_overspeed_add', 'fadd')),
    'glide_add_1824': (0x7000c867dc, 0x7000b730cc, _glide(0x1e212800, 'rt_glide_overspeed_add', 'fadd')),
    'surf_contact': (0x70011e9e74, 0x70010d60e4, _surf_contact),
    'surf_boost_remove': (0x70011e9e94, 0x70010d6104, _surf_boost_remove),
    'surf_jump_request': (0x70011ea3d4, 0x70010d6644, _surf_jump_request),
    'phys_solver_steps': (0x700156f930, 0x700145b790, _solver_steps),
    'kf_angle': (0x70012d57fc, 0x70011c19ac, _kf_angle),
    'demo_move_arrive': (0x7000c711dc, 0x7000b5dacc, _demo_move_arrive),
    'rail_point_radius': (0x7000c89d4c, 0x7000b7663c, _rail_point_radius),
    'phys_tick': (0x70000f5e20, 0x70000f4540, _phys_tick),
    'phys_tick_mt': (0x700012644c, 0x7000124b6c, _phys_tick),
    'phys_motion_tick': (0x700011f95c, 0x700011e07c, _phys_motion_tick),
    'phys_motion_tick_c': (0x70001207cc, 0x700011eeec, _phys_motion_tick),
    'snd_frame_floor': (0x7001551004, 0x700143ce64, _snd_frame_floor),
    'gui_speed': (0x7001280ee8, 0x700116d0e8, _gui_speed),
    'quick_menu_capture_alpha': (0x7000e26a38, 0x7000d13728, _quick_menu_capture_alpha),
}
for _a190, _a182, _f in HIGH_FPS_SITES.values():
    PATCHES_190[_a190] = _f
    PATCHES_182[_a182] = _f


# Continuous 40/60 FPS smoothness sites for BOTW 1.9.0 (non-overlapping with upstream HIGH_FPS_SITES; arrow gravity
# and GUI speed are handled by upstream's _arrow_gravity and _gui_speed above).
def _phys190_shield_surf(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0x1e210c00, hex(w)  # fcsel s0, s0, s1, eq
    return ('{ extern bool phys190_shield_surf_cpu(Cpu *); '
            'if (!phys190_shield_surf_cpu(c)) c->v[0] = (uint32_t)(COND_EQ(c) ? c->v[0] : c->v[1]); }'
            f'  /* {a:#x}: fcsel s0, s0, s1, eq (ShieldSurf continuous dt; tools/patches.py) */')


def _phys190_slope_slide(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0x1e280c08, hex(w)  # fcsel s8, s0, s8, eq
    return ('{ extern bool phys190_slope_slide_cpu(Cpu *); '
            'if (!phys190_slope_slide_cpu(c)) c->v[8] = (uint32_t)(COND_EQ(c) ? c->v[0] : c->v[8]); }'
            f'  /* {a:#x}: fcsel s8, s0, s8, eq (SlopeSlide continuous dt; tools/patches.py) */')


def _phys190_time_mult(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0x7100041f, hex(w)  # cmp w0, #0x1
    return ('{ extern bool phys190_time_mult_update_cpu(Cpu *); '
            '(void)phys190_time_mult_update_cpu(c); (void)subs32(c, (uint32_t)c->x[0], 1u); }'
            f'  /* {a:#x}: cmp w0, #1 (VFR::TimeSpeedMultiplier::update continuous; tools/patches.py) */')


def _phys190_demo_fade(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0x1e210800, hex(w)  # fmul s0, s0, s1
    return ('{ extern bool phys190_demo_fade_cpu(Cpu *); '
            'if (!phys190_demo_fade_cpu(c)) { float s0_, s1_, r_; '
            'memcpy(&s0_, &c->v[0], 4); memcpy(&s1_, &c->v[1], 4); r_ = s0_ * s1_; '
            'c->v[0] = 0; memcpy(&c->v[0], &r_, 4); } }'
            f'  /* {a:#x}: fmul s0, s0, s1 (Demo fade continuous dt; tools/patches.py) */')


def _phys190_cam_zoom_s10(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0xbc68592a, hex(w)  # ldr s10, [x9, w8, uxtw #2]
    return ('{ extern bool phys190_cam_zoom_s10_cpu(Cpu *); '
            'if (!phys190_cam_zoom_s10_cpu(c)) c->v[10] = LD32(c->x[9] + ((uint64_t)(uint32_t)c->x[8] << 2)); }'
            f'  /* {a:#x}: ldr s10 (Camera zoom continuous dt; tools/patches.py) */')


def _phys190_cam_zoom_s9(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0x1e210c09, hex(w)  # fcsel s9, s0, s1, eq
    return ('{ extern bool phys190_cam_zoom_s9_cpu(Cpu *); '
            'if (!phys190_cam_zoom_s9_cpu(c)) c->v[9] = (uint32_t)(COND_EQ(c) ? c->v[0] : c->v[1]); }'
            f'  /* {a:#x}: fcsel s9 (Camera zoom continuous dt; tools/patches.py) */')


def _phys190_cam_zoom_s1(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0xbc695901, hex(w)  # ldr s1, [x8, w9, uxtw #2]
    return ('{ extern bool phys190_cam_zoom_s1_cpu(Cpu *); '
            'if (!phys190_cam_zoom_s1_cpu(c)) c->v[1] = LD32(c->x[8] + ((uint64_t)(uint32_t)c->x[9] << 2)); }'
            f'  /* {a:#x}: ldr s1 (Camera zoom clamp continuous dt; tools/patches.py) */')


def _phys190_interval_div(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0x1ac00a81, hex(w)  # udiv w1, w20, w0
    return ('{ extern bool phys190_interval_div_cpu(Cpu *); '
            'if (!phys190_interval_div_cpu(c)) c->x[1] = udiv32((uint32_t)c->x[20], (uint32_t)c->x[0]); }'
            f'  /* {a:#x}: udiv w1, w20, w0 (VFR interval divider; tools/patches.py) */')


def _phys190_cloth_stride(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0x1a880128, hex(w)  # csel w8, w9, w8, eq
    return ('{ extern bool phys190_armor_cloth_stride_cpu(Cpu *); '
            'if (!phys190_armor_cloth_stride_cpu(c)) c->x[8] = (uint32_t)(COND_EQ(c) ? c->x[9] : c->x[8]); }'
            f'  /* {a:#x}: csel w8, w9, w8, eq (Armor/Player cloth stride; tools/patches.py) */')


PATCHES_190[0x70011ea8c8] = _phys190_shield_surf
PATCHES_190[0x7000cb01f8] = _phys190_slope_slide
PATCHES_190[0x700151d574] = _phys190_time_mult
PATCHES_190[0x700125f128] = _phys190_demo_fade
PATCHES_190[0x7000de8f78] = _phys190_cam_zoom_s10
PATCHES_190[0x7000de8f8c] = _phys190_cam_zoom_s9
PATCHES_190[0x7000de8fd4] = _phys190_cam_zoom_s1
PATCHES_190[0x70005830d8] = _phys190_interval_div
PATCHES_190[0x70010bc864] = _phys190_cloth_stride


def patches_for(build_id):
    """The patches for a module, by its build id (sdk and anything unknown: none)."""
    return {BUILD_1_0_0: PATCHES, BUILD_1_6_0: PATCHES_160, BUILD_1_8_2: PATCHES_182, BUILD_1_9_0: PATCHES_190}.get(build_id[:32], {})
