// The scene camera of frame generation (runtime/nvn/vulkan/scene_cam.h): finding it in a constant buffer, and the
// reprojection between two frames, against points projected directly. tools/test_scene_cam.sh
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "../runtime/nvn/vulkan/scene_cam.h"

static CamM4 persp(double fovy, double aspect, double n, double f) {
    double t = 1 / tan(fovy / 2);
    return (CamM4){{{t / aspect, 0, 0, 0}, {0, t, 0, 0}, {0, 0, -(f + n) / (f - n), -2 * f * n / (f - n)}, {0, 0, -1, 0}}};
}
static CamM4 view_at(double yaw, double pitch, double x, double y, double z) {  // R (p - c)
    double cy = cos(yaw), sy = sin(yaw), cp = cos(pitch), sp = sin(pitch), c[3] = {x, y, z};
    CamM4 v = {{{cy, 0, -sy, 0}, {sy * sp, cp, cy * sp, 0}, {sy * cp, -sp, cy * cp, 0}, {0, 0, 0, 1}}};
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) v.m[i][3] -= v.m[i][j] * c[j];
    return v;
}
static void put(float *u, int row, const CamM4 *m, int rows) {
    for (int i = 0; i < rows; i++) for (int j = 0; j < 4; j++) u[(row + i) * 4 + j] = (float)m->m[i][j];
}
static void project(const CamM4 *m, const double p[3], double o[4]) {
    for (int i = 0; i < 4; i++) o[i] = m->m[i][0] * p[0] + m->m[i][1] * p[1] + m->m[i][2] * p[2] + m->m[i][3];
}

int main(void) {
    CamM4 p = persp(0.8727, 16.0 / 9, 1, 25000), v = view_at(0.7, -0.2, -1800, 230, 1650), vp = cam_mul(&p, &v), inv;
    assert(cam_inv(&v, &inv));
    enum { N = 0x920 / 4 };
    float u[N];
    CamLayout l;
    // both orders the known offset of P (+0x70) allows, with an inverse view (as rigid as the view) and noise around
    for (int order = 0; order < 2; order++) {
        srand(1);
        for (int i = 0; i < N; i++) u[i] = (float)(rand() % 10001) / 1000 - 5;
        int rv = order ? 4 : 0, rq = order ? 0 : 3;
        put(u, rv, &v, 3), put(u, rq, &vp, 4), put(u, 7, &p, 4), put(u, 11, &inv, 3);
        assert(scene_cam_find(u, N, &l) && l.view == rv && l.vp == rq && l.proj == 7);
        CamM4 v2, vp2;
        assert(cam_read(u, &l, &v2, &vp2));
        u[l.vp * 4 + 1] += 0.05f;  // (a view-projection of another camera: none)
        assert(!cam_read(u, &l, &v2, &vp2) && !scene_cam_find(u, N, &l));
    }
    for (int i = 0; i < N; i++) u[i] = 0;
    assert(!scene_cam_find(u, N, &l));
    assert(!scene_cam_find(u, 8, &l));
    // the reprojection: a point's pixel and stored depth in one frame give its place in the other
    CamM4 vb = view_at(0.74, -0.21, -1799.5, 230.1, 1649.2), vpb = cam_mul(&p, &vb);
    double worst = 0;
    for (int zo = 0; zo < 2; zo++) {
        CamM4 a = vp, b = vpb;
        if (zo) for (int j = 0; j < 4; j++) a.m[2][j] = 0.5 * (a.m[2][j] + a.m[3][j]), b.m[2][j] = 0.5 * (b.m[2][j] + b.m[3][j]);
        float r[16];
        assert(cam_reproj(&a, &b, zo, r));
        for (int k = 0; k < 400; k++) {
            double d = pow(10, 0.5 + 3.5 * (k % 20) / 19.0), x = (k / 20 - 10) / 20.0 * d, y = ((k * 7) % 20 - 10) / 30.0 * d;
            double e[4] = {x, y, -d, 1}, w[3], c0[4], c1[4];
            for (int i = 0; i < 3; i++) w[i] = inv.m[i][0] * e[0] + inv.m[i][1] * e[1] + inv.m[i][2] * e[2] + inv.m[i][3];
            project(&a, w, c0), project(&b, w, c1);
            double z = c0[2] / c0[3], q[4];
            if (!zo) z = 0.5 * z + 0.5;
            float s[4] = {(float)(c0[0] / c0[3]), (float)(c0[1] / c0[3]), (float)z, 1};
            for (int i = 0; i < 4; i++) q[i] = r[i * 4] * s[0] + r[i * 4 + 1] * s[1] + r[i * 4 + 2] * s[2] + r[i * 4 + 3] * s[3];
            double ex = fabs(q[0] / q[3] - c1[0] / c1[3]) * 960, ey = fabs(q[1] / q[3] - c1[1] / c1[3]) * 540;
            if (ex > worst) worst = ex;
            if (ey > worst) worst = ey;
        }
        float cut, far_d;
        int32_t rev;
        cam_near_cut(&a, zo, 6, &cut, &far_d, &rev);
        assert(!rev && cut > 0.8f && cut < 0.9f && far_d > cut && far_d < 1);  // (1 - 1/6 at 6 m, the near plane at 1)
        cam_near_cut(&a, zo, 0.5, &cut, &far_d, &rev);
        assert(cut < -1e29f);  // (nearer than the near plane: nothing is cut)
        assert(fabsf(cam_depth_inf(&a, zo) - 1) < 1e-3f);
    }
    printf("reprojection: at most %.3f pixels off at 1920x1080\n", worst);
    assert(worst < 0.25);
    assert(!cam_cut(&v, &vb, 8, 0.6));
    CamM4 far_v = view_at(0.7, -0.2, -1700, 230, 1650), turned = view_at(2.0, -0.2, -1800, 230, 1650);
    assert(cam_cut(&v, &far_v, 8, 0.6) && cam_cut(&v, &turned, 8, 0.6));
    puts("scene camera PASS");
    return 0;
}
