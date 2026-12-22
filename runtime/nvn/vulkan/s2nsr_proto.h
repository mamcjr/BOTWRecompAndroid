// S2NSR's messages between the host (runtime/nvn/vulkan/npu_client.c and the features, in the game's process) and the NPU helper (android/s2nsr/s2nsr_helper.c: libs2nsr.so in the app's
// :npu process, S2nsrService). Qualcomm's QNN runtime is proprietary, so it is loaded only in the helper, a separate program the host talks to over a Unix socket
// (SOCK_SEQPACKET, the abstract name LARECOMP_NPU_SOCK; the helper takes only its own uid's connections). Two connections: the control one (HELLO, BUFS, GRAPH: the
// session; the helper's process ends when it closes) and the exec one (ATTACH, then EXEC and FREE), so a frame's network never waits behind a build.
// Every request gets one s2_reply; the helper's log lines (QNN's warnings) come first as S2_LOG messages on the same connection.
// The buffers: the GPU's hardware buffers for the slots' A (the packed input) and B (the residual), whose dma-buf descriptors go with BUFS (SCM_RIGHTS: A0..A3 then B0..B3).
#ifndef S2NSR_PROTO_H
#define S2NSR_PROTO_H
#include <stdint.h>

// Version 2: S2NFG (Swap2 Neural Frame Generation) shares the helper: its own control connection (HELLO again: the session already up is
// reused; the process ends when the last control connection closes), FG_BUFS and FG_GRAPH there, FG_EXEC on an exec connection of its own
#define S2NSR_PROTO 2
enum { S2_HELLO = 1, S2_BUFS, S2_GRAPH, S2_ATTACH, S2_EXEC, S2_FREE, S2_FG_BUFS, S2_FG_GRAPH, S2_FG_EXEC, S2_REPLY = 100, S2_LOG };
enum { S2_NSLOT = 4, S2_NGRAPH = 4 };

// Every message starts with this
typedef struct { uint32_t type, proto; } s2_hdr;

// HELLO: the libraries' folder (QNN's runtime unpacked by the launcher), the NPU's power mode (burst, turbo, nom, svs, default), the network (0: the trained one when the
// weights are there, else the sharpening alone; 's', 'm', 'l': the stand-in bodies), the sharpening's amount and the weights file
typedef struct { s2_hdr h; char libdir[256], power[16], weights[400]; int32_t net; float sharp; } s2_hello;
// BUFS: the slots' buffers (+ 2 * nslot descriptors)
typedef struct { s2_hdr h; uint32_t nslot; uint64_t abytes, bbytes; } s2_bufs;
// GRAPH: build network gi for inputs up to w x h, every slot's A and B registered with it
typedef struct { s2_hdr h; int32_t gi; uint32_t w, hgt; } s2_graph;
// EXEC: run network gi from slot's A into its B; FREE: free network gi (its registrations, its context)
typedef struct { s2_hdr h; int32_t gi, slot; } s2_exec;

// S2NFG. FG_BUFS: its one slot's A (the two pre-aligned frames, 8 bytes a texel) and B (the residual and the blend, 4 bytes a texel), + 2 descriptors (A, B).
// FG_GRAPH: the network for w x h (its weights file, "NFGW": s2nsr_helper.c, Swap2-Native's fsr/s2nfg_train.py; none or missing: the stand-in of the same shape, its output zero).
// FG_EXEC: run it from A into B
typedef struct { s2_hdr h; uint64_t abytes, bbytes; } s2_fg_bufs;
typedef struct { s2_hdr h; uint32_t w, hgt; char weights[400]; } s2_fg_graph;

// The reply. HELLO: provider, api, power (the mode in force: "DCVS" when the setting was refused), trained. GRAPH: nops, layers, gmac, ms. EXEC: err (QNN's error), ms
typedef struct {
    s2_hdr h; int32_t ok, trained; uint32_t api_major, api_minor, nops, layers; uint64_t err; double gmac, ms;
    char provider[64], power[16], text[256];   // text: why, when not ok
} s2_reply;
// LOG: red 1 for QNN's errors
typedef struct { s2_hdr h; int32_t red; char text[384]; } s2_log;

#endif
