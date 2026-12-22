// The host side of the NPU helper (s2nsr_proto.h; android/s2nsr/s2nsr_helper.c, in the app's :npu process), shared by S2NSR (the upscaler) and S2NFG (frame
// generation): the connections and their requests, and the buffers the GPU and the NPU share. Android only (npu_client.c).
// The environment, set by the app (S2nsr.java) when the phone's NPU and QNN are there: LARECOMP_NPU_SOCK (the helper's abstract socket), LARECOMP_NPU_DIR (the
// folder of QNN's libraries), LARECOMP_NPU_POWER (burst, turbo, nom, svs, default; nom without it), LARECOMP_S2NSR_SHARP (0.5), LARECOMP_S2NSR_WEIGHTS and
// LARECOMP_S2NSR_NET (s, m, l: the stand-in bodies). LARECOMP_S2NFG_WEIGHTS goes with S2NFG's FG_GRAPH, so its own code reads it.
#pragma once
#include <stddef.h>
#include "vk.h"
#include "s2nsr_proto.h"

// A hardware buffer imported as a VkBuffer; fd is its data's dma-buf (what BUFS / FG_BUFS send), mapped our CPU map of it (never vkMapMemory'd)
typedef struct { void *ahb; int fd; void *mapped; size_t size; VkBuffer buf; VkDeviceMemory mem; } NpuBuf;

bool npu_offered(char *why, size_t n);
// A new connection to the helper. Tries for 10 s (its process may still be starting): call from a build thread. -1: failed
int npu_connect(char *why, size_t n);
// A request (with its nfd descriptors, at most 2 * S2_NSLOT), then the helper's reply; its log lines go to our log. true only when the reply says ok; false with
// the reason in why, for a refusal (*r is the reply) as for a dead connection (*r all zero). One thread at a time per connection
bool npu_ask(int fd, void *msg, size_t len, const int *fds, int nfd, s2_reply *r, char *why, size_t n);
bool npu_hello(int fd, s2_reply *r, char *why, size_t n);
void npu_timeout(int fd, int ms);  // a later reply slower than this is a failure
// A buffer of size bytes the GPU (storage, transfer) and the NPU share. false with the reason in why, *b then holding nothing
bool npu_buf_new(NpuBuf *b, size_t size, char *why, size_t n);
void npu_buf_free(NpuBuf *b);  // (nothing for a zeroed or failed one; the GPU must be done with it, the helper no longer running it)
