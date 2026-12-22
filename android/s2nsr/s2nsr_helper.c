// libs2nsr.so: the NPU helper of S2NSR (the upscaler) and S2NFG (frame generation), loaded only in the app's :npu process (S2nsrService.java), never in the
// game's. It holds everything that touches Qualcomm's QNN runtime (proprietary, never in the repository): the libraries, the device and its clock, the networks
// (built and compiled on the phone) and their runs. The host (runtime/nvn/vulkan/npu_client.c and the two features) keeps the GPU's side and asks for the
// networks and their runs over a Unix socket (runtime/nvn/vulkan/s2nsr_proto.h): the buffers are the GPU's hardware buffers, whose dma-buf descriptors come
// with BUFS / FG_BUFS and are registered with each network's context (no copy).
// MIT (from Swap2-Native, the same author); it links only Android's libraries and opens QNN's at run time.
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <jni.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <android/log.h>
#include "s2nsr_proto.h"
#include "QnnInterface.h"
#include "QnnMem.h"
#include "HTP/QnnHtpDevice.h"
#include "HTP/QnnHtpGraph.h"
#include "HTP/QnnHtpPerfInfrastructure.h"

#define TAG "s2nsr"
static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }

typedef struct {
    Qnn_ContextHandle_t ctx; Qnn_GraphHandle_t g;
    Qnn_Tensor_t tin, tout;
    Qnn_MemHandle_t ma[S2_NSLOT], mb[S2_NSLOT];
    uint32_t w, h;
} graph_t;
static struct {
    pthread_mutex_t mu;              // G and the log queue
    QNN_INTERFACE_VER_TYPE q;
    Qnn_LogHandle_t log; Qnn_BackendHandle_t be; Qnn_DeviceHandle_t dev;
    int ready, trained, net; float sharp; char wfile[400];
    int afd[S2_NSLOT], bfd[S2_NSLOT]; uint32_t nslot;
    graph_t G[S2_NGRAPH];
    char logq[16][384]; int logred[16], nlog;
    char fail[256];
    char provider[64], power[16]; uint32_t api_major, api_minor;   // HELLO's answer, again for a second session (S2NFG's)
    int nctl;                        // control connections open: the process ends when the last one closes
    // S2NFG's network (S2NFG's host): one slot, its own context; built and run beside S2NSR's
    struct { Qnn_ContextHandle_t ctx; Qnn_GraphHandle_t g; Qnn_Tensor_t tin, tout; Qnn_MemHandle_t ma, mb; int afd, bfd, trained; uint32_t w, h; } fg;
    pthread_mutex_t build_mu;        // one graph build at a time (the tensor and op name counters are shared)
} H = {.mu = PTHREAD_MUTEX_INITIALIZER, .build_mu = PTHREAD_MUTEX_INITIALIZER, .fg = {.afd = -1, .bfd = -1}};

// ---------- the log: QNN's lines, sent ahead of the next reply ----------
static void hlog(int red, const char *fmt, ...) {
    char b[384]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    __android_log_print(red ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, TAG, "%s", b);
    pthread_mutex_lock(&H.mu);
    if (H.nlog < 16) { snprintf(H.logq[H.nlog], sizeof H.logq[0], "%s", b); H.logred[H.nlog++] = red; }
    pthread_mutex_unlock(&H.mu);
}
static void qlog(const char *fmt, QnnLog_Level_t lvl, uint64_t ts, va_list ap) {
    (void)ts; if (lvl > QNN_LOG_LEVEL_WARN) return;
    char b[384]; vsnprintf(b, sizeof b, fmt, ap); size_t n = strlen(b); while (n && (b[n - 1] == '\n' || b[n - 1] == '\r')) b[--n] = 0;
    hlog(lvl == QNN_LOG_LEVEL_ERROR, "QNN: %s", b);
}
static int reply(int fd, s2_reply *r) {
    pthread_mutex_lock(&H.mu);
    for (int i = 0; i < H.nlog; i++) {
        s2_log l; memset(&l, 0, sizeof l); l.h.type = S2_LOG; l.h.proto = S2NSR_PROTO; l.red = H.logred[i]; snprintf(l.text, sizeof l.text, "%s", H.logq[i]);
        send(fd, &l, sizeof l, MSG_NOSIGNAL);
    }
    H.nlog = 0;
    pthread_mutex_unlock(&H.mu);
    r->h.type = S2_REPLY; r->h.proto = S2NSR_PROTO;
    return send(fd, r, sizeof *r, MSG_NOSIGNAL) == (ssize_t)sizeof *r;
}

// ---------- the graph ----------
static unsigned g_ntens, g_nop; static double g_macs; static Qnn_GraphHandle_t g_graph;   // (the graph being built: one build at a time, on the control connection)
#define QCHK(x) do { Qnn_ErrorHandle_t e_ = (x); if (e_ != QNN_SUCCESS) { snprintf(H.fail, sizeof H.fail, "%s failed (QNN error %lu)", #x, (unsigned long)e_); return 0; } } while (0)

typedef struct { Qnn_Tensor_t t; uint32_t d[4]; } T;   // NHWC
static Qnn_QuantizeParams_t qp(float scale, int32_t off) {
    Qnn_QuantizeParams_t p = QNN_QUANTIZE_PARAMS_INIT; p.encodingDefinition = QNN_DEFINITION_DEFINED; p.quantizationEncoding = QNN_QUANTIZATION_ENCODING_SCALE_OFFSET;
    p.scaleOffsetEncoding.scale = scale; p.scaleOffsetEncoding.offset = off; return p;
}
// The tensors' quantization (real = scale * (q + offset)): the input 0..1 in 1/255 steps; the residual -0.5..0.5; the stand-in body's activations, whatever they hold
#define Q_IN qp(1.0f / 255, 0)
#define Q_RES qp(1.0f / 255, -128)
#define Q_ACT qp(1.0f / 64, -128)
static T *tensor(Qnn_TensorType_t type, uint32_t rank, const uint32_t *dims, Qnn_DataType_t dt, Qnn_QuantizeParams_t qparams, void *data, uint32_t bytes) {
    T *x = calloc(1, sizeof *x); char *name = malloc(24); if (!x || !name) return NULL;
    snprintf(name, 24, "t%u", g_ntens++);
    Qnn_Tensor_t init = QNN_TENSOR_INIT; x->t = init; memcpy(x->d, dims, rank * 4);
    x->t.v1.name = name; x->t.v1.type = type; x->t.v1.dataType = dt; x->t.v1.quantizeParams = qparams; x->t.v1.rank = rank; x->t.v1.dimensions = x->d;
    x->t.v1.memType = QNN_TENSORMEMTYPE_RAW;
    if (data) { x->t.v1.clientBuf.data = data; x->t.v1.clientBuf.dataSize = bytes; }
    if (H.q.tensorCreateGraphTensor(g_graph, &x->t) != QNN_SUCCESS) return NULL;
    return x;
}
static T *act(uint32_t h, uint32_t w, uint32_t c, Qnn_TensorType_t type, Qnn_QuantizeParams_t q) { uint32_t d[4] = {1, h, w, c}; return tensor(type, 4, d, QNN_DATATYPE_UFIXED_POINT_8, q, NULL, 0); }
static Qnn_Param_t scalar_u32(const char *name, uint32_t v) { Qnn_Param_t p = QNN_PARAM_INIT; p.paramType = QNN_PARAMTYPE_SCALAR; p.name = name; p.scalarParam.dataType = QNN_DATATYPE_UINT_32; p.scalarParam.uint32Value = v; return p; }
static Qnn_Param_t scalar_bool(const char *name, int v) { Qnn_Param_t p = QNN_PARAM_INIT; p.paramType = QNN_PARAMTYPE_SCALAR; p.name = name; p.scalarParam.dataType = QNN_DATATYPE_BOOL_8; p.scalarParam.bool8Value = (uint8_t)v; return p; }
static int tensor_u32(Qnn_Param_t *p, const char *name, uint32_t rank, const uint32_t *dims, const uint32_t *vals, uint32_t n) {
    uint32_t *copy = malloc(n * 4); if (!copy) return 0; memcpy(copy, vals, n * 4);
    Qnn_QuantizeParams_t none = QNN_QUANTIZE_PARAMS_INIT;
    T *x = tensor(QNN_TENSOR_TYPE_STATIC, rank, dims, QNN_DATATYPE_UINT_32, none, copy, n * 4); if (!x) return 0;
    Qnn_Param_t init = QNN_PARAM_INIT; *p = init; p->paramType = QNN_PARAMTYPE_TENSOR; p->name = name; p->tensorParam = x->t; return 1;
}
static int node(const char *type, Qnn_Param_t *params, uint32_t np, T **in, uint32_t ni, T *out) {
    Qnn_OpConfig_t op = QNN_OPCONFIG_INIT; char *name = malloc(24);
    Qnn_Tensor_t *ins = malloc(ni * sizeof *ins), *outs = malloc(sizeof *outs);
    if (!name || !ins || !outs) return 0;
    snprintf(name, 24, "op%u", g_nop++);
    for (uint32_t i = 0; i < ni; i++) ins[i] = in[i]->t;
    outs[0] = out->t;
    op.v1.name = name; op.v1.packageName = "qti.aisw"; op.v1.typeName = type; op.v1.numOfParams = np; op.v1.params = params;
    op.v1.numOfInputs = ni; op.v1.inputTensors = ins; op.v1.numOfOutputs = 1; op.v1.outputTensors = outs;
    return H.q.graphAddNode(g_graph, op) == QNN_SUCCESS;
}
static uint32_t g_rng = 12345; static float rnd(void) { g_rng = g_rng * 1664525u + 1013904223u; return ((g_rng >> 8) / 16777216.0f) - 0.5f; }
// A k x k convolution, stride s, same padding, then a ReLU when relu. w: the weights as floats [k][k][cin][cout] (NULL: arbitrary ones, for cost only); the output quantized as oq
static T *conv(T *in, uint32_t cout, uint32_t k, uint32_t s, int relu, const float *w, Qnn_QuantizeParams_t oq) {
    if (!in) return NULL;
    uint32_t h = in->d[1], wd_ = in->d[2], cin = in->d[3], p = k / 2;
    uint32_t oh = (h + 2 * p - k) / s + 1, ow = (wd_ + 2 * p - k) / s + 1;
    uint32_t wd[4] = {k, k, cin, cout}, n = k * k * cin * cout, bd[1] = {cout};
    float mx = 1e-6f; if (w) for (uint32_t i = 0; i < n; i++) mx = fmaxf(mx, fabsf(w[i]));
    float ws = w ? mx / 127 : 0.5f / sqrtf((float)(k * k * cin)) / 20;
    uint8_t *wv = malloc(n); int32_t *bv = calloc(cout, 4); if (!wv || !bv) return NULL;
    for (uint32_t i = 0; i < n; i++) { int v = w ? (int)lrintf(w[i] / ws) : (int)(rnd() * 40); wv[i] = (uint8_t)(128 + (v < -128 ? -128 : v > 127 ? 127 : v)); }
    float in_scale = in->t.v1.quantizeParams.scaleOffsetEncoding.scale;
    T *wt = tensor(QNN_TENSOR_TYPE_STATIC, 4, wd, QNN_DATATYPE_UFIXED_POINT_8, qp(ws, -128), wv, n);
    T *bt = tensor(QNN_TENSOR_TYPE_STATIC, 1, bd, QNN_DATATYPE_SFIXED_POINT_32, qp(ws * in_scale, 0), bv, cout * 4);
    uint32_t sd[1] = {2}, sv[2] = {s, s}, pd[2] = {2, 2}, pv[4] = {p, p, p, p}, dv[2] = {1, 1};
    Qnn_Param_t *ps = malloc(4 * sizeof *ps); if (!wt || !bt || !ps) return NULL;
    if (!tensor_u32(&ps[0], "stride", 1, sd, sv, 2) || !tensor_u32(&ps[1], "pad_amount", 2, pd, pv, 4) || !tensor_u32(&ps[2], "dilation", 1, sd, dv, 2)) return NULL;
    ps[3] = scalar_u32("group", 1);
    T *out = act(oh, ow, cout, QNN_TENSOR_TYPE_NATIVE, oq); if (!out) return NULL;
    T *ins[3] = {in, wt, bt}; if (!node("Conv2d", ps, 4, ins, 3, out)) return NULL;
    g_macs += (double)oh * ow * k * k * cin * cout;
    if (!relu) return out;
    T *r = act(oh, ow, cout, QNN_TENSOR_TYPE_NATIVE, oq); T *ri[1] = {out};
    return r && node("Relu", NULL, 0, ri, 1, r) ? r : NULL;
}
// A trained layer: k x k, stride 1, same padding; w [k][k][cin][cout] and bias[cout] as floats, quantized here per tensor (weights symmetric in uint8 with offset -128,
// the bias in int32 at the weights' scale times the input's); the output into out (its quantization: a ReLU layer's 0 .. 255 x its scale, so the uint8 store is the ReLU)
static int conv_into(T *in, T *out, uint32_t k, const float *w, const float *bias) {
    uint32_t cin = in->d[3], cout = out->d[3], p = k / 2, n = k * k * cin * cout;
    uint32_t wd[4] = {k, k, cin, cout}, bd[1] = {cout}, sd[1] = {2}, sv[2] = {1, 1}, pd[2] = {2, 2}, pv[4] = {p, p, p, p}, dv[2] = {1, 1};
    float mx = 1e-8f; for (uint32_t i = 0; i < n; i++) mx = fmaxf(mx, fabsf(w[i]));
    float ws = mx / 127, in_scale = in->t.v1.quantizeParams.scaleOffsetEncoding.scale;
    uint8_t *wv = malloc(n); int32_t *bv = malloc(cout * 4); Qnn_Param_t *ps = malloc(4 * sizeof *ps); if (!wv || !bv || !ps) return 0;
    for (uint32_t i = 0; i < n; i++) { int v = (int)lrintf(w[i] / ws); wv[i] = (uint8_t)(128 + (v < -127 ? -127 : v > 127 ? 127 : v)); }
    for (uint32_t i = 0; i < cout; i++) bv[i] = (int32_t)lrint((double)bias[i] / ((double)ws * in_scale));
    T *wt = tensor(QNN_TENSOR_TYPE_STATIC, 4, wd, QNN_DATATYPE_UFIXED_POINT_8, qp(ws, -128), wv, n);
    T *bt = tensor(QNN_TENSOR_TYPE_STATIC, 1, bd, QNN_DATATYPE_SFIXED_POINT_32, qp(ws * in_scale, 0), bv, cout * 4);
    if (!wt || !bt || !tensor_u32(&ps[0], "stride", 1, sd, sv, 2) || !tensor_u32(&ps[1], "pad_amount", 2, pd, pv, 4) || !tensor_u32(&ps[2], "dilation", 1, sd, dv, 2)) return 0;
    ps[3] = scalar_u32("group", 1);
    T *ins[3] = {in, wt, bt}; if (!node("Conv2d", ps, 4, ins, 3, out)) return 0;
    g_macs += (double)in->d[1] * in->d[2] * k * k * cin * cout;
    return 1;
}
// The trained network's file (Swap2-Native's fsr/ndsr_npu_train.py: "NDSW", version 1, the layers): its graph from in [1,h,w,4] to out [1,h,w,16]
static int trained_net(const char *path, T *in, T *out, uint32_t *layers) {
    FILE *f = fopen(path, "rb"); if (!f) { snprintf(H.fail, sizeof H.fail, "the weights %s cannot be opened (errno %d)", path, errno); return 0; }
    char mg[4]; uint32_t ver = 0, nl = 0; int ok = fread(mg, 1, 4, f) == 4 && !memcmp(mg, "NDSW", 4) && fread(&ver, 4, 1, f) == 1 && ver == 1 && fread(&nl, 4, 1, f) == 1 && nl >= 1 && nl <= 32;
    T *x = in;
    for (uint32_t l = 0; ok && l < nl; l++) {
        uint32_t h[4]; float sc;
        if (fread(h, 4, 4, f) != 4 || fread(&sc, 4, 1, f) != 1 || h[0] < 1 || h[0] > 7 || h[1] != x->d[3] || h[2] < 1 || h[2] > 256) { ok = 0; break; }
        size_t n = (size_t)h[0] * h[0] * h[1] * h[2]; float *w = malloc(n * 4), *b = malloc(h[2] * 4);
        if (!w || !b || fread(w, 4, n, f) != n || fread(b, 4, h[2], f) != h[2]) { free(w); free(b); ok = 0; break; }
        int last = l + 1 == nl;
        if (last && (h[2] != out->d[3] || h[3])) { free(w); free(b); ok = 0; break; }
        T *y = last ? out : act(x->d[1], x->d[2], h[2], QNN_TENSOR_TYPE_NATIVE, qp(sc > 0 ? sc : 1.0f / 64, 0));
        if (!y || !conv_into(x, y, h[0], w, b)) { free(w); free(b); snprintf(H.fail, sizeof H.fail, "layer %u of %s was refused (QNN's log says why)", l, path); fclose(f); return 0; }
        x = y; free(w); free(b);
    }
    fclose(f);
    if (!ok) { snprintf(H.fail, sizeof H.fail, "%s is not a weights file for this network (NDSW 1, 4 channels in, 16 out)", path); return 0; }
    *layers = nl; return 1;
}
static T *resize(T *in, uint32_t oh, uint32_t ow) {
    if (!in) return NULL;
    T *out = act(oh, ow, in->d[3], QNN_TENSOR_TYPE_NATIVE, in->t.v1.quantizeParams);
    Qnn_Param_t *ps = malloc(2 * sizeof *ps); if (!out || !ps) return NULL;
    ps[0] = scalar_bool("align_corners", 0); ps[1] = scalar_bool("half_pixel_centers", 1);
    T *ins[1] = {in}; return node("ResizeBilinear", ps, 2, ins, 1, out) ? out : NULL;
}
static T *add(T *a, T *b, T *out) {
    if (!a || !b) return NULL;
    if (!out) out = act(a->d[1], a->d[2], a->d[3], QNN_TENSOR_TYPE_NATIVE, a->t.v1.quantizeParams);
    T *ins[2] = {a, b}; return out && node("ElementWiseAdd", NULL, 0, ins, 2, out) ? out : NULL;
}
// The stand-in body (the probe's networks at the input's size; LARECOMP_S2NSR_NET): its last layer's weights are zero
static T *body(int net, T *in) {
    uint32_t h = in->d[1], w = in->d[2]; float *zero = calloc(3 * 3 * 48 * 4, sizeof(float)); if (!zero) return NULL;
    T *x;
    switch (net) {
    case 's': x = conv(in, 16, 3, 1, 1, NULL, Q_ACT); x = conv(x, 16, 3, 1, 1, NULL, Q_ACT); return conv(x, 4, 3, 1, 0, zero, Q_RES);
    case 'm': {
        T *e1 = conv(in, 32, 3, 2, 1, NULL, Q_ACT); e1 = conv(e1, 32, 3, 1, 1, NULL, Q_ACT);
        T *e2 = conv(e1, 64, 3, 2, 1, NULL, Q_ACT); e2 = conv(e2, 64, 3, 1, 1, NULL, Q_ACT); e2 = conv(e2, 32, 1, 1, 0, NULL, Q_ACT);
        T *u1 = e1 ? resize(e2, e1->d[1], e1->d[2]) : NULL; u1 = add(u1, e1, NULL); u1 = conv(u1, 32, 3, 1, 1, NULL, Q_ACT);
        T *u0 = resize(u1, h, w); u0 = conv(u0, 16, 3, 1, 1, NULL, Q_ACT); return conv(u0, 4, 3, 1, 0, zero, Q_RES); }
    default: {   // 'l'
        T *e1 = conv(in, 48, 3, 2, 1, NULL, Q_ACT); e1 = conv(e1, 48, 3, 1, 1, NULL, Q_ACT);
        T *e2 = conv(e1, 96, 3, 2, 1, NULL, Q_ACT); e2 = conv(e2, 96, 3, 1, 1, NULL, Q_ACT);
        T *e3 = conv(e2, 128, 3, 2, 1, NULL, Q_ACT); e3 = conv(e3, 128, 3, 1, 1, NULL, Q_ACT); e3 = conv(e3, 96, 1, 1, 0, NULL, Q_ACT);
        T *u2 = e2 ? resize(e3, e2->d[1], e2->d[2]) : NULL; u2 = add(u2, e2, NULL); u2 = conv(u2, 96, 3, 1, 1, NULL, Q_ACT); u2 = conv(u2, 48, 1, 1, 0, NULL, Q_ACT);
        T *u1 = e1 ? resize(u2, e1->d[1], e1->d[2]) : NULL; u1 = add(u1, e1, NULL); u1 = conv(u1, 48, 3, 1, 1, NULL, Q_ACT);
        T *u0 = resize(u1, h, w); u0 = conv(u0, 24, 3, 1, 1, NULL, Q_ACT); return conv(u0, 4, 3, 1, 0, zero, Q_RES); }
    }
}
// Network gi for inputs up to w x h: its own context, the graph, its compile, every slot's A and B registered for its shapes
static int make_graph(int gi, uint32_t w, uint32_t h, uint32_t *layers) {
    graph_t *G = &H.G[gi]; G->w = w; G->h = h;
    g_ntens = g_nop = 0; g_macs = 0;
    QCHK(H.q.contextCreate(H.be, H.dev, NULL, &G->ctx));
    QnnHtpGraph_CustomConfig_t hc; memset(&hc, 0, sizeof hc);
    hc.option = QNN_HTP_GRAPH_CONFIG_OPTION_OPTIMIZATION; hc.optimizationOption.type = QNN_HTP_GRAPH_OPTIMIZATION_TYPE_FINALIZE_OPTIMIZATION_FLAG; hc.optimizationOption.floatValue = 3;
    QnnGraph_Config_t gc = {.option = QNN_GRAPH_CONFIG_OPTION_CUSTOM, .customConfig = &hc}; const QnnGraph_Config_t *gcs[2] = {&gc, NULL};
    QCHK(H.q.graphCreate(G->ctx, "ndsr", gcs, &G->g));
    g_graph = G->g;
    T *in = act(h, w, 4, QNN_TENSOR_TYPE_APP_WRITE, Q_IN), *out = act(h, w, H.trained ? 16 : 4, QNN_TENSOR_TYPE_APP_READ, Q_RES);
    if (!in || !out) { snprintf(H.fail, sizeof H.fail, "the graph's input or output tensor was refused"); return 0; }
    float k[3 * 3 * 4 * 4]; memset(k, 0, sizeof k);   // the sharpening: amount x (the texel - the 3x3 box), each channel from itself
    for (int y = 0; y < 3; y++) for (int x = 0; x < 3; x++) for (int c = 0; c < 4; c++) k[((y * 3 + x) * 4 + c) * 4 + c] = H.sharp * ((y == 1 && x == 1 ? 1.0f : 0.0f) - 1.0f / 9);
    *layers = 0;
    if (H.trained) { if (!trained_net(H.wfile, in, out, layers)) return 0; }
    else if (H.net) {
        T *sh = conv(in, 4, 3, 1, 0, k, Q_RES), *b = sh ? body(H.net, in) : NULL;
        if (!add(sh, b, out)) { snprintf(H.fail, sizeof H.fail, "the network's layers were refused (QNN's log says which)"); return 0; }
    } else {   // the sharpening into the output itself
        uint32_t wd[4] = {3, 3, 4, 4}, bd[1] = {4}, sd[1] = {2}, sv[2] = {1, 1}, pd[2] = {2, 2}, pv[4] = {1, 1, 1, 1}, dv[2] = {1, 1};
        float mx = 1e-6f; for (int i = 0; i < 144; i++) mx = fmaxf(mx, fabsf(k[i]));
        float ws = mx / 127; uint8_t *wv = malloc(144); int32_t *bv = calloc(4, 4); Qnn_Param_t *ps = malloc(4 * sizeof *ps);
        if (!wv || !bv || !ps) return 0;
        for (int i = 0; i < 144; i++) wv[i] = (uint8_t)(128 + (int)lrintf(k[i] / ws));
        T *wt = tensor(QNN_TENSOR_TYPE_STATIC, 4, wd, QNN_DATATYPE_UFIXED_POINT_8, qp(ws, -128), wv, 144), *bt = tensor(QNN_TENSOR_TYPE_STATIC, 1, bd, QNN_DATATYPE_SFIXED_POINT_32, qp(ws / 255, 0), bv, 16);
        if (!wt || !bt || !tensor_u32(&ps[0], "stride", 1, sd, sv, 2) || !tensor_u32(&ps[1], "pad_amount", 2, pd, pv, 4) || !tensor_u32(&ps[2], "dilation", 1, sd, dv, 2)) return 0;
        ps[3] = scalar_u32("group", 1);
        T *ins[3] = {in, wt, bt};
        if (!node("Conv2d", ps, 4, ins, 3, out)) { snprintf(H.fail, sizeof H.fail, "the sharpening layer was refused (QNN's log says why)"); return 0; }
        g_macs += (double)w * h * 9 * 16;
    }
    G->tin = in->t; G->tout = out->t;
    QCHK(H.q.graphFinalize(G->g, NULL, NULL));
    for (uint32_t i = 0; i < H.nslot; i++) {
        Qnn_MemDescriptor_t md = QNN_MEM_DESCRIPTOR_INIT;
        md.memShape.numDim = 4; md.memShape.dimSize = in->d; md.dataType = QNN_DATATYPE_UFIXED_POINT_8; md.memType = QNN_MEM_TYPE_ION;   // (DMA_BUF crashed in memRegister on QNN 2.47; ION takes a dma-buf fd)
        md.ionInfo.fd = H.afd[i]; QCHK(H.q.memRegister(G->ctx, &md, 1, &G->ma[i]));
        md.memShape.dimSize = out->d; md.ionInfo.fd = H.bfd[i]; QCHK(H.q.memRegister(G->ctx, &md, 1, &G->mb[i]));
    }
    return 1;
}
static void free_graph(int gi) {
    graph_t *G = &H.G[gi];
    if (!G->ctx) return;
    H.q.memDeRegister(G->ma, H.nslot); H.q.memDeRegister(G->mb, H.nslot);
    if (H.q.contextFree(G->ctx, NULL) != QNN_SUCCESS) hlog(1, "an older network's context was not freed");
    G->ctx = NULL; G->g = NULL;
}

// ---------- S2NFG's network (Swap2 Neural Frame Generation; trained by Swap2-Native's fsr/s2nfg_train.py) ----------
// In: [1,h,w,8] uint8 (1/255): the two frames pre-aligned to the generated one's time by the GPU (their camera's motion over the scene's depth), RGB and a
// mask each (the HUD's, the alignment's confidence). Out: [1,h,w,4] uint8 ((q - 128) / 255): the residual's RGB and the blend's correction, which the GPU adds at the
// full size. Convolutions only (no GridSample: the warps are the GPU's), INT8, a small U-Net.
// The weights file (little-endian): "NFGW", uint32 version 1, uint32 layers; per layer: uint32 op, k, stride, cin, cout, relu, src, add; float the output's scale;
// for op 0 (a k x k convolution, the given stride, same padding, on tensor src) float weights[k][k][cin][cout] (HWIO) and bias[cout]; op 1 (up-add): tensor src
// resized (bilinear) to tensor add's size, plus tensor add. Tensors: 0 the input, l + 1 layer l's output; the last layer is the output (a convolution to 4 channels,
// no ReLU). A ReLU's output is 0 .. 255 x scale; any other, (q - 128) x scale
static int fg_conv(T *in, T *out, uint32_t k, uint32_t s, const float *w, const float *bias) {
    uint32_t cin = in->d[3], cout = out->d[3], p = k / 2, n = k * k * cin * cout;
    uint32_t wd[4] = {k, k, cin, cout}, bd[1] = {cout}, sd[1] = {2}, sv[2] = {s, s}, pd[2] = {2, 2}, pv[4] = {p, p, p, p}, dv[2] = {1, 1};
    float mx = 1e-8f; for (uint32_t i = 0; i < n; i++) mx = fmaxf(mx, fabsf(w[i]));
    float ws = mx / 127, in_scale = in->t.v1.quantizeParams.scaleOffsetEncoding.scale;
    uint8_t *wv = malloc(n); int32_t *bv = malloc(cout * 4); Qnn_Param_t *ps = malloc(4 * sizeof *ps); if (!wv || !bv || !ps) return 0;
    for (uint32_t i = 0; i < n; i++) { int v = (int)lrintf(w[i] / ws); wv[i] = (uint8_t)(128 + (v < -127 ? -127 : v > 127 ? 127 : v)); }
    for (uint32_t i = 0; i < cout; i++) bv[i] = (int32_t)lrint((double)bias[i] / ((double)ws * in_scale));
    T *wt = tensor(QNN_TENSOR_TYPE_STATIC, 4, wd, QNN_DATATYPE_UFIXED_POINT_8, qp(ws, -128), wv, n);
    T *bt = tensor(QNN_TENSOR_TYPE_STATIC, 1, bd, QNN_DATATYPE_SFIXED_POINT_32, qp(ws * in_scale, 0), bv, cout * 4);
    if (!wt || !bt || !tensor_u32(&ps[0], "stride", 1, sd, sv, 2) || !tensor_u32(&ps[1], "pad_amount", 2, pd, pv, 4) || !tensor_u32(&ps[2], "dilation", 1, sd, dv, 2)) return 0;
    ps[3] = scalar_u32("group", 1);
    T *ins[3] = {in, wt, bt}; if (!node("Conv2d", ps, 4, ins, 3, out)) return 0;
    g_macs += (double)out->d[1] * out->d[2] * k * k * cin * cout;
    return 1;
}
// The stand-in (no weights file): the default shape (Swap2-Native's fsr/s2nfg_train.py's Net), arbitrary weights, the last layer zero: the cost of the real one, a picture of the
// GPU's alignment alone. Rows: op, k, stride, cin, cout, relu, src, add
static const uint32_t k_fg_shape[][8] = {
    {0, 3, 1, 8, 16, 1, 0, 0},   {0, 3, 2, 16, 32, 1, 1, 0},  {0, 3, 1, 32, 32, 1, 2, 0},  {0, 3, 2, 32, 64, 1, 3, 0},  {0, 3, 1, 64, 64, 1, 4, 0},
    {0, 3, 1, 64, 64, 1, 5, 0},  {0, 1, 1, 64, 32, 1, 6, 0},  {1, 0, 0, 32, 32, 1, 7, 3},  {0, 3, 1, 32, 32, 1, 8, 0},  {0, 1, 1, 32, 16, 1, 9, 0},
    {1, 0, 0, 16, 16, 1, 10, 1}, {0, 3, 1, 16, 16, 1, 11, 0}, {0, 3, 1, 16, 4, 0, 12, 0}};
enum { FG_MAXL = 48 };
static int fg_net(const char *path, T *in, T *out, uint32_t *layers, int *trained) {
    FILE *f = path && *path ? fopen(path, "rb") : NULL;
    uint32_t nl = sizeof k_fg_shape / sizeof *k_fg_shape;
    *trained = 0;
    if (f) {
        char mg[4]; uint32_t ver = 0;
        if (fread(mg, 1, 4, f) != 4 || memcmp(mg, "NFGW", 4) || fread(&ver, 4, 1, f) != 1 || ver != 1 || fread(&nl, 4, 1, f) != 1 || nl < 1 || nl > FG_MAXL) {
            fclose(f); snprintf(H.fail, sizeof H.fail, "%s is not an S2NFG weights file (NFGW 1)", path); return 0; }
        *trained = 1;
    } else if (path && *path) hlog(0, "S2NFG: no weights at %s: the stand-in network (its output zero: the GPU's alignment alone)", path);
    T *t[FG_MAXL + 1]; t[0] = in;
    for (uint32_t l = 0; l < nl; l++) {
        uint32_t h[8]; float sc = 1.0f / 64;
        if (f) { if (fread(h, 4, 8, f) != 8 || fread(&sc, 4, 1, f) != 1) goto bad; }
        else memcpy(h, k_fg_shape[l], sizeof h);
        uint32_t op = h[0], k = h[1], s = h[2], cin = h[3], cout = h[4], relu = h[5], src = h[6], addi = h[7];
        int last = l + 1 == nl;
        if (src > l || addi > l || (op == 0 && (k < 1 || k > 7 || (s != 1 && s != 2) || cin != t[src]->d[3] || cout < 1 || cout > 256)) || (op == 1 && (t[src]->d[3] != t[addi]->d[3] || cout != cin)) || op > 1) goto bad;
        if (last && (op != 0 || cout != 4 || relu || s != 1 || t[src]->d[1] != out->d[1] || t[src]->d[2] != out->d[2])) goto bad;
        if (!(sc > 0)) sc = 1.0f / 64;
        Qnn_QuantizeParams_t oq = relu ? qp(sc, 0) : qp(sc, -128);
        if (op == 0) {
            uint32_t ih = t[src]->d[1], iw = t[src]->d[2], p = k / 2, oh = (ih + 2 * p - k) / s + 1, ow = (iw + 2 * p - k) / s + 1;
            size_t n = (size_t)k * k * cin * cout; float *w = malloc(n * 4), *b = calloc(cout, 4);
            if (!w || !b) { free(w); free(b); goto bad; }
            if (f) { if (fread(w, 4, n, f) != n || fread(b, 4, cout, f) != cout) { free(w); free(b); goto bad; } }
            else for (size_t i = 0; i < n; i++) w[i] = last ? 0.0f : rnd() / sqrtf((float)(k * k * cin));
            T *y = last ? out : act(oh, ow, cout, QNN_TENSOR_TYPE_NATIVE, oq);
            int ok = y && fg_conv(t[src], y, k, s, w, b);
            free(w); free(b);
            if (!ok) { if (f) fclose(f); snprintf(H.fail, sizeof H.fail, "S2NFG layer %u was refused (QNN's log says why)", l); return 0; }
            if (relu && !last) {   // (the uint8 store at offset 0 clips at 0, but QNN wants the ReLU: a node of its own, folded by the compiler)
                T *r = act(oh, ow, cout, QNN_TENSOR_TYPE_NATIVE, oq); T *ri[1] = {y};
                if (!r || !node("Relu", NULL, 0, ri, 1, r)) { if (f) fclose(f); snprintf(H.fail, sizeof H.fail, "S2NFG layer %u's ReLU was refused", l); return 0; }
                y = r;
            }
            t[l + 1] = y;
        } else {
            T *a = t[addi], *r = resize(t[src], a->d[1], a->d[2]), *y = act(a->d[1], a->d[2], cout, QNN_TENSOR_TYPE_NATIVE, oq);
            if (!r || !y || !add(r, a, y)) { if (f) fclose(f); snprintf(H.fail, sizeof H.fail, "S2NFG layer %u (up-add) was refused", l); return 0; }
            t[l + 1] = y;
        }
    }
    if (f) fclose(f);
    *layers = nl; return 1;
bad:
    if (f) fclose(f);
    snprintf(H.fail, sizeof H.fail, "%s: a layer does not fit the network (NFGW 1: 8 channels in, 4 out at the input's size)", f ? path : "the stand-in");
    return 0;
}
static void fg_free(void) {
    if (!H.fg.ctx) return;
    if (H.fg.ma) H.q.memDeRegister(&H.fg.ma, 1);
    if (H.fg.mb) H.q.memDeRegister(&H.fg.mb, 1);
    H.q.contextFree(H.fg.ctx, NULL);
    H.fg.ctx = NULL; H.fg.g = NULL; H.fg.ma = H.fg.mb = NULL;
}
static int fg_graph(uint32_t w, uint32_t h, const char *weights, uint32_t *layers) {
    fg_free();
    g_ntens = g_nop = 0; g_macs = 0;
    QCHK(H.q.contextCreate(H.be, H.dev, NULL, &H.fg.ctx));
    QnnHtpGraph_CustomConfig_t hc; memset(&hc, 0, sizeof hc);
    hc.option = QNN_HTP_GRAPH_CONFIG_OPTION_OPTIMIZATION; hc.optimizationOption.type = QNN_HTP_GRAPH_OPTIMIZATION_TYPE_FINALIZE_OPTIMIZATION_FLAG; hc.optimizationOption.floatValue = 3;
    QnnGraph_Config_t gc = {.option = QNN_GRAPH_CONFIG_OPTION_CUSTOM, .customConfig = &hc}; const QnnGraph_Config_t *gcs[2] = {&gc, NULL};
    QCHK(H.q.graphCreate(H.fg.ctx, "s2nfg", gcs, &H.fg.g));
    g_graph = H.fg.g;
    T *in = act(h, w, 8, QNN_TENSOR_TYPE_APP_WRITE, Q_IN), *out = act(h, w, 4, QNN_TENSOR_TYPE_APP_READ, Q_RES);
    if (!in || !out) { snprintf(H.fail, sizeof H.fail, "S2NFG: the graph's input or output tensor was refused"); return 0; }
    if (!fg_net(weights, in, out, layers, &H.fg.trained)) return 0;
    H.fg.tin = in->t; H.fg.tout = out->t; H.fg.w = w; H.fg.h = h;
    QCHK(H.q.graphFinalize(H.fg.g, NULL, NULL));
    Qnn_MemDescriptor_t md = QNN_MEM_DESCRIPTOR_INIT;
    md.memShape.numDim = 4; md.memShape.dimSize = in->d; md.dataType = QNN_DATATYPE_UFIXED_POINT_8; md.memType = QNN_MEM_TYPE_ION;
    md.ionInfo.fd = H.fg.afd; QCHK(H.q.memRegister(H.fg.ctx, &md, 1, &H.fg.ma));
    md.memShape.dimSize = out->d; md.ionInfo.fd = H.fg.bfd; QCHK(H.q.memRegister(H.fg.ctx, &md, 1, &H.fg.mb));
    return 1;
}

// ---------- the session: the libraries, the device at its clock ----------
static int hello(const s2_hello *m, s2_reply *r) {
    if (H.ready) {   // a second session (S2NFG beside S2NSR, or the other way round): the libraries and the device as they are
        snprintf(r->provider, sizeof r->provider, "%s", H.provider); snprintf(r->power, sizeof r->power, "%s", H.power);
        r->api_major = H.api_major; r->api_minor = H.api_minor; r->trained = H.trained;
        return 1;
    }
    const char *dir = m->libdir;
    char adsp[640]; snprintf(adsp, sizeof adsp, "%s;/vendor/lib/rfsa/adsp;/vendor/dsp/cdsp;/system/lib/rfsa/adsp;/dsp", dir);
    setenv("ADSP_LIBRARY_PATH", adsp, 1);
    // Loaded by path, the stubs first: libQnnHtp.so opens them by name later, which finds them loaded (an app's linker namespace does not search this folder)
    DIR *d = opendir(dir); struct dirent *e; char p[512];
    if (!d) { snprintf(H.fail, sizeof H.fail, "no folder %s with QNN's libraries", dir); return 0; }
    while ((e = readdir(d))) if (!strncmp(e->d_name, "libQnnHtpV", 10) && strstr(e->d_name, "Stub.so")) {
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (!dlopen(p, RTLD_NOW | RTLD_GLOBAL)) hlog(1, "%s: %s", e->d_name, dlerror());
    }
    closedir(d);
    snprintf(p, sizeof p, "%s/libQnnHtpPrepare.so", dir); if (!dlopen(p, RTLD_NOW | RTLD_GLOBAL)) hlog(1, "libQnnHtpPrepare.so: %s (the network cannot be compiled here)", dlerror());
    snprintf(p, sizeof p, "%s/libQnnHtp.so", dir);
    void *lib = dlopen(p, RTLD_NOW | RTLD_LOCAL);
    if (!lib) { snprintf(H.fail, sizeof H.fail, "libQnnHtp.so: %s", dlerror()); return 0; }
    typedef Qnn_ErrorHandle_t (*getp_fn)(const QnnInterface_t ***, uint32_t *);
    getp_fn getp = (getp_fn)dlsym(lib, "QnnInterface_getProviders");
    const QnnInterface_t **prov = NULL; uint32_t np = 0;
    if (!getp || getp(&prov, &np) != QNN_SUCCESS || !np) { snprintf(H.fail, sizeof H.fail, "libQnnHtp.so gives no QNN provider"); return 0; }
    H.q = prov[0]->QNN_INTERFACE_VER_NAME;
    snprintf(r->provider, sizeof r->provider, "%s", prov[0]->providerName ? prov[0]->providerName : "?");
    r->api_major = prov[0]->apiVersion.coreApiVersion.major; r->api_minor = prov[0]->apiVersion.coreApiVersion.minor;
    QCHK(H.q.logCreate(qlog, QNN_LOG_LEVEL_WARN, &H.log));
    QCHK(H.q.backendCreate(H.log, NULL, &H.be));
    QCHK(H.q.deviceCreate(H.log, NULL, &H.dev));
    // The NPU's clock. burst: DCVS off, the core and the bus at their top voltage corner, never asleep, the CPU polling for each result (the probe's NPU was 3x slower
    // under QNN's DCVS). turbo | nom | svs: DCVS off at that corner, asleep between frames, no polling. default: QNN's own DCVS
    static const struct { const char *name; uint32_t corner; } pw[] = {{"burst", DCVS_VOLTAGE_VCORNER_MAX_VOLTAGE_CORNER}, {"turbo", DCVS_VOLTAGE_VCORNER_TURBO},
        {"nom", DCVS_VOLTAGE_VCORNER_NOM}, {"svs", DCVS_VOLTAGE_VCORNER_SVS}};
    int pk = -1; for (int i = 0; i < 4; i++) if (!strcmp(m->power, pw[i].name)) pk = i;
    if (pk < 0 && strcmp(m->power, "default")) { hlog(1, "the power mode %s is not burst, turbo, nom, svs or default: burst", m->power); pk = 0; }
    if (pk >= 0) {
        QnnDevice_Infrastructure_t iv = NULL; int set = 0;
        if (H.q.deviceGetInfrastructure(&iv) == QNN_SUCCESS && iv) {
            QnnHtpDevice_Infrastructure_t *infra = (QnnHtpDevice_Infrastructure_t *)iv; uint32_t pid = 0;
            if (infra->perfInfra.createPowerConfigId(0, 0, &pid) == QNN_SUCCESS) {
                QnnHtpPerfInfrastructure_PowerConfig_t pc; memset(&pc, 0, sizeof pc);
                pc.option = QNN_HTP_PERF_INFRASTRUCTURE_POWER_CONFIGOPTION_DCVS_V3;
                QnnHtpPerfInfrastructure_DcvsV3_t *dv = &pc.dcvsV3Config; dv->contextId = pid; dv->setDcvsEnable = 1; dv->dcvsEnable = 0;
                dv->powerMode = QNN_HTP_PERF_INFRASTRUCTURE_POWERMODE_PERFORMANCE_MODE;
                dv->setSleepLatency = 1; dv->sleepLatency = pk ? 1000 : 40; dv->setSleepDisable = 1; dv->sleepDisable = pk ? 0 : 1;
                dv->setBusParams = 1; dv->busVoltageCornerMin = dv->busVoltageCornerTarget = dv->busVoltageCornerMax = (QnnHtpPerfInfrastructure_VoltageCorner_t)pw[pk].corner;
                dv->setCoreParams = 1; dv->coreVoltageCornerMin = dv->coreVoltageCornerTarget = dv->coreVoltageCornerMax = (QnnHtpPerfInfrastructure_VoltageCorner_t)pw[pk].corner;
                QnnHtpPerfInfrastructure_PowerConfig_t pc2; memset(&pc2, 0, sizeof pc2); pc2.option = QNN_HTP_PERF_INFRASTRUCTURE_POWER_CONFIGOPTION_RPC_POLLING_TIME; pc2.rpcPollingTimeConfig = pk ? 0 : 9999;
                const QnnHtpPerfInfrastructure_PowerConfig_t *pcs[] = {&pc, &pc2, NULL};
                set = infra->perfInfra.setPowerConfig(pid, pcs) == QNN_SUCCESS;
            }
        }
        if (!set) { hlog(1, "the %s power setting was refused: QNN's DCVS sets the clock", pw[pk].name); pk = -1; }
    }
    snprintf(r->power, sizeof r->power, "%s", pk < 0 ? "DCVS" : pw[pk].name);
    H.net = m->net; H.sharp = m->sharp; snprintf(H.wfile, sizeof H.wfile, "%s", m->weights);
    struct stat wst; H.trained = !H.net && H.wfile[0] && !stat(H.wfile, &wst);
    r->trained = H.trained;
    snprintf(H.provider, sizeof H.provider, "%s", r->provider); snprintf(H.power, sizeof H.power, "%s", r->power); H.api_major = r->api_major; H.api_minor = r->api_minor;
    H.ready = 1;
    return 1;
}

// ---------- the connections ----------
static int recv_msg(int fd, void *buf, size_t n, int *fds, int nfd) {
    struct iovec iov = {buf, n};
    char cbuf[CMSG_SPACE(sizeof(int) * 2 * S2_NSLOT)]; memset(cbuf, 0, sizeof cbuf);
    struct msghdr mh = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = cbuf, .msg_controllen = sizeof cbuf};
    ssize_t r = recvmsg(fd, &mh, MSG_CMSG_CLOEXEC);
    if (r <= 0) return (int)r;
    int got = 0;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&mh); c; c = CMSG_NXTHDR(&mh, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
            int k = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int)); int *p = (int *)CMSG_DATA(c);
            for (int i = 0; i < k; i++) { if (fds && got < nfd) fds[got++] = p[i]; else close(p[i]); }
        }
    if (fds) for (int i = got; i < nfd; i++) fds[i] = -1;
    return (int)r;
}
// The control connection: the session. Its end (the game's process gone) ends this process too, so the next game starts from a fresh one
static void control(int fd) {
    union { s2_hdr h; s2_hello hello; s2_bufs bufs; s2_graph graph; s2_fg_bufs fgb; s2_fg_graph fgg; char raw[1024]; } m;
    pthread_mutex_lock(&H.mu); H.nctl++; pthread_mutex_unlock(&H.mu);
    for (;;) {
        int fds[2 * S2_NSLOT];
        int n = recv_msg(fd, &m, sizeof m, fds, 2 * S2_NSLOT);
        if (n <= 0) break;
        s2_reply r; memset(&r, 0, sizeof r); H.fail[0] = 0;
        if (m.h.proto != S2NSR_PROTO) { snprintf(r.text, sizeof r.text, "protocol %u, this helper speaks %u", m.h.proto, S2NSR_PROTO); reply(fd, &r); break; }
        double t = now_ms();
        pthread_mutex_lock(&H.build_mu);   // (HELLO, the graphs: one control request at a time across the sessions)
        switch (m.h.type) {
        case S2_HELLO: r.ok = hello(&m.hello, &r); break;
        case S2_FG_BUFS:
            if (!H.ready || fds[1] < 0) { snprintf(H.fail, sizeof H.fail, "FG_BUFS: no session, or its buffers missing"); for (int i = 0; i < 2; i++) if (fds[i] >= 0) close(fds[i]); break; }
            fg_free();
            if (H.fg.afd >= 0) close(H.fg.afd);
            if (H.fg.bfd >= 0) close(H.fg.bfd);
            H.fg.afd = fds[0]; H.fg.bfd = fds[1];
            r.ok = 1; break;
        case S2_FG_GRAPH: {
            uint32_t layers = 0; m.fgg.weights[sizeof m.fgg.weights - 1] = 0;
            if (!H.ready || H.fg.afd < 0 || !m.fgg.w || !m.fgg.hgt) { snprintf(H.fail, sizeof H.fail, "FG_GRAPH: no session or no buffers"); break; }
            int ok = fg_graph(m.fgg.w, m.fgg.hgt, m.fgg.weights, &layers);
            if (!ok) fg_free();
            r.ok = ok; r.nops = g_nop; r.layers = layers; r.gmac = g_macs / 1e9; r.trained = H.fg.trained; break; }
        case S2_BUFS:
            if (!H.ready || m.bufs.nslot != S2_NSLOT || fds[2 * S2_NSLOT - 1] < 0) { snprintf(H.fail, sizeof H.fail, "BUFS: %u slots or their buffers missing", m.bufs.nslot); break; }
            H.nslot = m.bufs.nslot;
            for (int i = 0; i < S2_NSLOT; i++) { H.afd[i] = fds[i]; H.bfd[i] = fds[S2_NSLOT + i]; }
            r.ok = 1; break;
        case S2_GRAPH: {
            int gi = m.graph.gi; uint32_t layers = 0;
            if (!H.ready || !H.nslot || gi < 0 || gi >= S2_NGRAPH || H.G[gi].ctx) { snprintf(H.fail, sizeof H.fail, "GRAPH %d: no session, or that place is in use", gi); break; }
            int ok = make_graph(gi, m.graph.w, m.graph.hgt, &layers);
            if (!ok) free_graph(gi);
            r.ok = ok; r.nops = g_nop; r.layers = layers; r.gmac = g_macs / 1e9; break; }
        default: snprintf(H.fail, sizeof H.fail, "message %u on the control connection", m.h.type);
        }
        pthread_mutex_unlock(&H.build_mu);
        r.ms = now_ms() - t;
        if (!r.ok) snprintf(r.text, sizeof r.text, "%s", H.fail[0] ? H.fail : "refused");
        if (!reply(fd, &r)) break;
    }
    pthread_mutex_lock(&H.mu); int left = --H.nctl; pthread_mutex_unlock(&H.mu);
    close(fd);
    if (left > 0) { __android_log_print(ANDROID_LOG_INFO, TAG, "a session ended, %d still open", left); return; }
    __android_log_print(ANDROID_LOG_INFO, TAG, "the game's session ended: this process ends");
    _exit(0);
}
// The exec connection: the frames' runs and the older networks' frees, on a thread of their own
static void exec_conn(int fd) {
    union { s2_hdr h; s2_exec exec; char raw[256]; } m;
    for (;;) {
        int n = recv_msg(fd, &m, sizeof m, NULL, 0);
        if (n <= 0) break;
        s2_reply r; memset(&r, 0, sizeof r);
        if (m.h.type == S2_FG_EXEC) {   // S2NFG: its network from A into B
            double t = now_ms();
            if (!H.fg.ctx || !H.fg.ma || !H.fg.mb) snprintf(r.text, sizeof r.text, "S2NFG: the network is not built");
            else {
                Qnn_Tensor_t ti = H.fg.tin, to = H.fg.tout;
                ti.v1.memType = to.v1.memType = QNN_TENSORMEMTYPE_MEMHANDLE; ti.v1.memHandle = H.fg.ma; to.v1.memHandle = H.fg.mb;
                Qnn_ErrorHandle_t e = H.q.graphExecute(H.fg.g, &ti, 1, &to, 1, NULL, NULL);
                r.ok = e == QNN_SUCCESS; r.err = (uint64_t)e;
            }
            r.ms = now_ms() - t;
            if (!reply(fd, &r)) break;
            continue;
        }
        int gi = m.exec.gi, slot = m.exec.slot;
        if (gi < 0 || gi >= S2_NGRAPH || slot < 0 || slot >= S2_NSLOT || !H.G[gi].ctx) { snprintf(r.text, sizeof r.text, "network %d, slot %d: not built", gi, slot); reply(fd, &r); continue; }
        graph_t *G = &H.G[gi];
        double t = now_ms();
        if (m.h.type == S2_EXEC) {
            Qnn_Tensor_t ti = G->tin, to = G->tout;
            ti.v1.memType = to.v1.memType = QNN_TENSORMEMTYPE_MEMHANDLE; ti.v1.memHandle = G->ma[slot]; to.v1.memHandle = G->mb[slot];
            Qnn_ErrorHandle_t e = H.q.graphExecute(G->g, &ti, 1, &to, 1, NULL, NULL);
            r.ok = e == QNN_SUCCESS; r.err = (uint64_t)e;
        } else if (m.h.type == S2_FREE) { free_graph(gi); r.ok = 1; }
        else snprintf(r.text, sizeof r.text, "message %u on the exec connection", m.h.type);
        r.ms = now_ms() - t;
        if (!reply(fd, &r)) break;
    }
    close(fd);
}
static void *conn_thread(void *arg) {
    int fd = (int)(intptr_t)arg;
    s2_hdr h;
    if (recv(fd, &h, sizeof h, MSG_PEEK) != (ssize_t)sizeof h) { close(fd); return NULL; }
    if (h.type == S2_ATTACH) { recv(fd, &h, sizeof h, 0); s2_reply r; memset(&r, 0, sizeof r); r.ok = H.ready; reply(fd, &r); exec_conn(fd); }
    else control(fd);
    return NULL;
}
static void *listen_thread(void *arg) {
    int ls = (int)(intptr_t)arg;
    for (;;) {
        int fd = accept4(ls, NULL, NULL, SOCK_CLOEXEC);
        if (fd < 0) { if (errno == EINTR) continue; __android_log_print(ANDROID_LOG_ERROR, TAG, "accept: errno %d", errno); usleep(100000); continue; }
        struct ucred cr; socklen_t cl = sizeof cr;
        if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &cl) || cr.uid != getuid()) { close(fd); continue; }   // this app's own processes only
        pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&th, &at, conn_thread, (void *)(intptr_t)fd)) close(fd);
    }
    return NULL;
}

// S2nsrService.nativeStart(name): listen on the abstract socket name (S2nsr.java passes it to the host as LARECOMP_NPU_SOCK). 0, or the errno
JNIEXPORT jint JNICALL Java_com_botwrecompandroid_S2nsrService_nativeStart(JNIEnv *env, jclass cls, jstring jname) {
    (void)cls;
    static int started; if (started) return 0;
    const char *name = (*env)->GetStringUTFChars(env, jname, NULL);
    struct sockaddr_un a; memset(&a, 0, sizeof a); a.sun_family = AF_UNIX;
    size_t n = strlen(name); if (n > sizeof a.sun_path - 2) n = sizeof a.sun_path - 2;
    memcpy(a.sun_path + 1, name, n);
    (*env)->ReleaseStringUTFChars(env, jname, name);
    int ls = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (ls < 0) return errno;
    if (bind(ls, (struct sockaddr *)&a, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n)) || listen(ls, 4)) { int e = errno; close(ls); return e; }
    pthread_t th;
    if (pthread_create(&th, NULL, listen_thread, (void *)(intptr_t)ls)) { close(ls); return EAGAIN; }
    pthread_detach(th);
    started = 1;
    return 0;
}
