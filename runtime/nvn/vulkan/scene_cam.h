// The game's 3D camera, for what needs a frame's motion: Swap2 Neural Frame Generation (s2nfg.c) and the NPU upscaler
// (s2nsr.c). Plain C without Vulkan: tools/test_scene_cam.c runs it on the PC.
//
// Where it is: the G-buffer's vertex shaders take the view's constants in their first buffer (0x920 bytes; the
// projection at +0x70, found with LARECOMP_FIND_PROJ, hle/widescreen.c). The buffer's other matrices were never written
// down, so they are not assumed: scene_cam_find looks for a perspective projection P, a rigid 3x4 view V and a 4x4
// matrix equal to P x V in the same buffer. Three matrices that agree are the camera; anything else gives no camera
// (and so no generated frames), not a wrong one. Rows of four floats, column vectors (clip = P V x), as nn::g3d's.
//
// The matrix math is in double: in float the far field trembled (Swap2-Native's vka_tsr_cam.h, which this is after).
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef struct { double m[4][4]; } CamM4;  // row-major: m[row][column]

static inline CamM4 cam_mul(const CamM4 *a, const CamM4 *b) {
    CamM4 r;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            double s = 0;
            for (int k = 0; k < 4; k++) s += a->m[i][k] * b->m[k][j];
            r.m[i][j] = s;
        }
    return r;
}

// Gauss-Jordan with partial pivoting; false: singular
static inline bool cam_inv(const CamM4 *a, CamM4 *o) {
    double w[4][8];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) w[i][j] = a->m[i][j], w[i][j + 4] = i == j;
    for (int c = 0; c < 4; c++) {
        int p = c;
        double best = fabs(w[c][c]), scale = 0;
        for (int r = 0; r < 4; r++) if (fabs(w[r][c]) > scale) scale = fabs(w[r][c]);
        for (int r = c + 1; r < 4; r++) if (fabs(w[r][c]) > best) best = fabs(w[r][c]), p = r;
        if (!(best > 1e-300) || !(best > 1e-12 * scale)) return false;
        if (p != c) for (int j = 0; j < 8; j++) { double t = w[c][j]; w[c][j] = w[p][j]; w[p][j] = t; }
        double inv = 1.0 / w[c][c];
        for (int j = 0; j < 8; j++) w[c][j] *= inv;
        for (int r = 0; r < 4; r++)
            if (r != c && w[r][c] != 0) {
                double f = w[r][c];
                for (int j = 0; j < 8; j++) w[r][j] -= f * w[c][j];
            }
    }
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) o->m[i][j] = w[i][j + 4];
    return true;
}

// From one frame's clip space (vp) to another's (to): to x inverse(vp), written as 16 floats, row-major, for a shader
// that multiplies (NDC x, NDC y, stored depth, 1). zero_one: the clip space's depth is 0..1 (nvnDeviceSetDepthMode near
// is zero), else -1..1, stored halved: folded in here, in double.
static inline bool cam_reproj(const CamM4 *vp, const CamM4 *to, bool zero_one, float out[16]) {
    CamM4 inv, r;
    if (!cam_inv(vp, &inv)) return false;
    r = cam_mul(to, &inv);
    if (!zero_one) for (int i = 0; i < 4; i++) r.m[i][3] -= r.m[i][2], r.m[i][2] *= 2;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            out[i * 4 + j] = (float)r.m[i][j];
            if (!isfinite(out[i * 4 + j])) return false;
        }
    return true;
}

// Clip z as a function of clip w, from a view-projection alone: z = al w + be. false: no perspective in it
static inline bool cam_depth_line(const CamM4 *vp, double *al, double *be) {
    const double *z = vp->m[2], *w = vp->m[3], ww = w[0] * w[0] + w[1] * w[1] + w[2] * w[2];
    if (!(ww > 1e-12)) return false;
    *al = (z[0] * w[0] + z[1] * w[1] + z[2] * w[2]) / ww;
    *be = z[3] - *al * w[3];
    return isfinite(*al) && isfinite(*be) && *be != 0;
}
// The stored depth at infinity
static inline float cam_depth_inf(const CamM4 *vp, bool zero_one) {
    double al, be;
    if (!cam_depth_line(vp, &al, &be)) return 1;
    return (float)(zero_one ? al : 0.5 * al + 0.5);
}
// The stored depth at a distance in the world's units (*cut) and at 100 times that (*far_d); *rev: the near plane is the
// larger depth. A distance within the near plane's, or no perspective: a cut nothing is nearer than
static inline void cam_near_cut(const CamM4 *vp, bool zero_one, double dist, float *cut, float *far_d, int32_t *rev) {
    double al, be;
    *rev = 0, *cut = -1e30f, *far_d = 1;
    if (!cam_depth_line(vp, &al, &be)) return;
    bool rv = be > 0;
    *rev = rv;
    if (rv) *cut = 1e30f, *far_d = 0;
    double wn = be / ((rv ? 1.0 : zero_one ? 0.0 : -1.0) - al);
    if (!(wn > 0) || !(dist > wn)) return;
    double c = al + be / dist, f = al + be / (100 * dist);
    *cut = (float)(zero_one ? c : 0.5 * c + 0.5), *far_d = (float)(zero_one ? f : 0.5 * f + 0.5);
}

// A cut between two views (a new scene, a warp, another camera): moved more than tmax units, or turned by more than amax
// radians about an axis. On the views, not the projections: a zoom is not a cut
static inline bool cam_cut(const CamM4 *v0, const CamM4 *v1, double tmax, double amax) {
    double d2 = 0;
    for (int j = 0; j < 3; j++) {  // (the camera's position: -R^T t)
        double c0 = 0, c1 = 0;
        for (int i = 0; i < 3; i++) c0 -= v0->m[i][j] * v0->m[i][3], c1 -= v1->m[i][j] * v1->m[i][3];
        d2 += (c0 - c1) * (c0 - c1);
    }
    if (!(d2 <= tmax * tmax)) return true;
    for (int i = 0; i < 3; i++) {
        double a = 0;
        for (int j = 0; j < 3; j++) a += v0->m[i][j] * v1->m[i][j];
        if (!(a >= cos(amax))) return true;
    }
    return false;
}

// ---- the camera in a constant buffer
typedef struct { int view, vp, proj; } CamLayout;  // the matrices' first rows (16 bytes each) in the buffer

static inline bool cam_proj_ok(const float *r) {  // a perspective projection, off-centre at most a little
    for (int i = 0; i < 16; i++) if (!isfinite(r[i])) return false;
    return r[0] > 0.05f && r[0] < 100 && r[5] > 0.05f && r[5] < 100 && r[1] == 0 && r[3] == 0 && r[4] == 0 && r[7] == 0 &&
           r[8] == 0 && r[9] == 0 && r[11] != 0 && r[12] == 0 && r[13] == 0 && r[14] == -1 && r[15] == 0 &&
           fabsf(r[2]) < 1 && fabsf(r[6]) < 1;
}
static inline bool cam_view_ok(const float *r) {  // three orthonormal rows and a translation
    for (int i = 0; i < 12; i++) if (!isfinite(r[i])) return false;
    for (int i = 0; i < 3; i++)
        for (int j = i; j < 3; j++) {
            float d = r[i * 4] * r[j * 4] + r[i * 4 + 1] * r[j * 4 + 1] + r[i * 4 + 2] * r[j * 4 + 2];
            if (!(fabsf(d - (i == j)) < 2e-3f)) return false;
        }
    return true;
}
// The view and P x V of a buffer whose matrices are at l, when its own view-projection there agrees with them
static inline bool cam_read(const float *u, const CamLayout *l, CamM4 *view, CamM4 *vp) {
    const float *pv = u + l->view * 4, *pp = u + l->proj * 4, *pq = u + l->vp * 4;
    if (!cam_proj_ok(pp) || !cam_view_ok(pv)) return false;
    CamM4 p;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            view->m[i][j] = i < 3 ? pv[i * 4 + j] : j == 3;
            p.m[i][j] = pp[i * 4 + j];
        }
    *vp = cam_mul(&p, view);
    // (each element against the size of its own terms: against its row's, the translation's thousands would let a wrong
    // rotation through)
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            double n = 0;
            for (int k = 0; k < 4; k++) n += fabs(p.m[i][k] * view->m[k][j]);
            if (!(fabs(vp->m[i][j] - pq[i * 4 + j]) <= 1e-4 * n + 1e-5)) return false;
        }
    return true;
}
// Looks for the three in a buffer of n floats; true: *l is where they are
static inline bool scene_cam_find(const float *u, size_t n, CamLayout *l) {
    int rows = (int)((n > 1024 ? 1024 : n) / 4);
    for (int p = 0; p + 4 <= rows; p++) {
        if (!cam_proj_ok(u + p * 4)) continue;
        for (int v = 0; v + 3 <= rows; v++) {
            if ((v < p + 4 && p < v + 3) || !cam_view_ok(u + v * 4)) continue;
            for (int q = 0; q + 4 <= rows; q++) {
                if ((q < p + 4 && p < q + 4) || (q < v + 3 && v < q + 4)) continue;
                CamM4 view, vp;
                CamLayout c = {v, q, p};
                if (cam_read(u, &c, &view, &vp)) { *l = c; return true; }
            }
        }
    }
    return false;
}
