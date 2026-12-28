// NVN implemented on the host. Guest NVN objects hold a pointer to a host object at offset 0;
// builders and small state objects store their fields directly in guest memory.
#pragma once
#include "../hle.h"
#include "tegra.h"

#define NVN(name) HLE_FUNC(#name, hle_##name)

// argument helpers
#define A(i) (c->x[(i)])
#define AP(i) ((void *)(uintptr_t)c->x[(i)])
#define AF(i) (*(float *)&c->v[(i)])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define RETF(f) do { c->v[0] = 0; *(float *)&c->v[0] = (f); } while (0)
#define HOST(T, guest) ((T *)(uintptr_t)(*(uint64_t *)(uintptr_t)(guest)))
#define SET_HOST(guest, p) (*(uint64_t *)(uintptr_t)(guest) = (uint64_t)(uintptr_t)(p))
#define G(T, base, off) (*(T *)((uint8_t *)(uintptr_t)(base) + (off)))

typedef struct NvnPool {
    uint64_t storage, size;
    uint32_t flags;
} NvnPool;

typedef struct NvnTexture {
    TexLayout layout;
    uint32_t target, format, flags, width, height, depth, levels, samples, ds_mode;
    uint8_t swizzle[4];
    uint64_t stride;
    uint64_t addr;  // guest address of texel storage
    NvnPool *pool;
    uint64_t pool_offset;
    void *backend;  // renderer-side texture
    uint64_t debug_id;
    char label[64];
    unsigned refs;  // owners + descriptor slots + deferred releases (objects.c, g_live_lock)
    unsigned owners;  // guest objects initialized to this texture (objects.c); none left: finalized
    bool finalized;
    struct NvnTexture *next, *prev, *hnext;  // (hnext: objects.c's description hash)
} NvnTexture;

typedef struct {
    uint32_t min_filter, mag_filter, wrap[3], compare_mode, compare_func, reduction;
    float lod_min, lod_max, lod_bias, max_aniso;
    float border[4];
    void *backend;
} NvnSamplerDesc;

// Our layout inside the guest NVNtextureView. NVN 55's struct is 16 bytes (its driver's SetDefaults clears exactly
// that; BOTW 1.8.2 keeps views at the end of heap blocks), so ours must fit in it: NVN 53's 0x28 bytes overran the
// next block's heap header. (SavageWindRecomp, MIT; it fits the older versions' larger struct too.)
typedef struct {
    uint16_t min_layer, num_layers, format;
    uint8_t setmask;  // which fields are overridden: 1 levels, 2 layers, 4 format, 8 swizzle, 16 ds mode, 32 target
    uint8_t target, ds_mode, base_level, num_levels;
    uint8_t swizzle[4];
} NvnTextureView;
_Static_assert(sizeof(NvnTextureView) <= 16, "NVNtextureView is 16 bytes in NVN 55");

typedef struct {
    NvnTexture *tex;
    NvnTextureView view;
    bool has_view;
} NvnTexEntry;

typedef struct NvnDescPool {
    uint64_t addr;
    int count;
    void *entries;  // NvnTexEntry[] or NvnSamplerDesc[]
    struct NvnDescPool *next;  // all descriptor allocations of this boot
} NvnDescPool;

typedef struct NvnShaderStage {
    uint32_t stage;           // NVNshaderStage
    uint64_t code_addr;       // GPU (== CPU) address of the code
    const uint8_t *control;   // control section
    uint32_t const_offset, const_size;  // compiler constants (bound as c1), within the code blob
    void *backend;
} NvnShaderStage;

typedef struct NvnProgram {
    NvnShaderStage stages[6];
    uint32_t stage_mask;
    void *backend;
    NvnShaderStage hit[2];  // its damage variant's vertex and fragment shaders (hit_variant.h, vulkan/hit_warm.inc)
    uint64_t hit_check;     // nvn_hit_check of them
    uint32_t hit_known;     // (written last)
    uint32_t is_hit;        // it is some program's damage variant itself (exec.c, LARECOMP_LOG_SKIPS)
} NvnProgram;

typedef struct NvnWindow {
    uint64_t textures[8];  // guest NVNtexture*
    int num, active, interval, next;
    int crop[4];
} NvnWindow;

typedef struct NvnSync {
    volatile int signaled;
    volatile uint64_t seq;  // GPU submission this fence belongs to (renderer_fence_seq), 0 = none
#ifdef __ANDROID__
    volatile uint64_t lseq;  // (LARECOMP_VK_ASYNC) the render thread's request that sets seq: wait for it first
    uint64_t frame;          // (LARECOMP_LOG_SYNC) the game frame it was placed in
#endif
} NvnSync;

// ---- command recording (stored in guest command memory)
typedef struct {
    uint64_t gmem;   // where records go (runtime/nvn/cmdbuf.c): the guest address of the current chunk, 0: host memory
    uint64_t mem;    // (host memory: its address)
    uint64_t size;   // chunk size (game bytes)
    uint64_t used;   // bytes used in chunk (game bytes)
    bool has_ctrl;   // records go to control memory (the game added some), command memory is only accounted
    uint64_t cmd_size, cmd_used;
    uint64_t start;  // first record of the list being recorded
    uint64_t callback, callback_data;
    bool recording;
    uint64_t guest;  // the guest NVNcommandBuffer*
    uint64_t shadow_page, shadow_mem;  // (cmdbuf.c write_at) the shadow page its records last went to: no lookup per record
    // nvnCommandBufferSetCopyRowStride / SetCopyImageStride: this command buffer's (0: tightly packed), baked into each
    // buffer <-> texture copy it records (cmdbuf.c), as NVN does - not a state the replay carries from list to list
    uint64_t copy_row_stride, copy_image_stride;
} NvnCmdBuf;

// One recorded command: header, the call's integer and float arguments, then copied data.
typedef struct {
    uint32_t op, size;  // size includes the header, multiple of 8
    uint64_t x[7];      // x1..x7 of the call
    float f[4];         // s0..s3 of the call
    uint8_t extra[];
} CmdRec;

enum {
    CMD_END = 0, CMD_JUMP, CMD_CALL,
    CMD_BIND_PROGRAM, CMD_BIND_BLEND, CMD_BIND_CHANNEL_MASK, CMD_BIND_COLOR, CMD_BIND_DEPTH_STENCIL,
    CMD_BIND_MULTISAMPLE, CMD_BIND_POLYGON, CMD_BIND_VERTEX_ATTRIB, CMD_BIND_VERTEX_STREAM,
    CMD_BIND_VERTEX_BUFFERS, CMD_BIND_UNIFORM_BUFFERS, CMD_BIND_STORAGE_BUFFERS, CMD_BIND_TEXTURES,
    CMD_BIND_IMAGES, CMD_SET_TEXTURE_POOL, CMD_SET_SAMPLER_POOL, CMD_SET_RENDER_TARGETS,
    CMD_SET_VIEWPORTS, CMD_SET_SCISSORS, CMD_SET_DEPTH_RANGES, CMD_SET_BLEND_COLOR, CMD_SET_STENCIL,
    CMD_SET_PRIMITIVE_RESTART, CMD_SET_ALPHA_REF, CMD_SET_DEPTH_BOUNDS, CMD_SET_POLYGON_OFFSET,
    CMD_SET_LINE_WIDTH, CMD_SET_POINT_SIZE, CMD_SET_SAMPLE_MASK, CMD_SET_RENDER_ENABLE,
    CMD_CLEAR_COLOR, CMD_CLEAR_DEPTH_STENCIL, CMD_CLEAR_TEXTURE, CMD_CLEAR_BUFFER,
    CMD_DRAW_ARRAYS, CMD_DRAW_ELEMENTS, CMD_DRAW_ARRAYS_INDIRECT, CMD_DRAW_ELEMENTS_INDIRECT,
    CMD_DISPATCH, CMD_DISPATCH_INDIRECT,
    CMD_COPY_BUFFER_TO_BUFFER, CMD_COPY_BUFFER_TO_TEXTURE, CMD_COPY_TEXTURE_TO_BUFFER,
    CMD_COPY_TEXTURE_TO_TEXTURE, CMD_DOWNSAMPLE, CMD_UPDATE_UNIFORM_BUFFER, CMD_FENCE_SYNC, CMD_WAIT_SYNC,
    CMD_BARRIER, CMD_SIGNAL_EVENT, CMD_WAIT_EVENT, CMD_REPORT_COUNTER, CMD_DISCARD_COLOR,
    CMD_DISCARD_DEPTH_STENCIL, CMD_SET_COPY_STRIDES, CMD_DRAW_TEXTURE, CMD_RESOLVE_DEPTH, CMD_SET_DEPTH_CLAMP,
    CMD_BIND_TEXTURES_DEFERRED,
    CMD_COUNT
};



// renderer backend (runtime/nvn/metal.m)
void backend_init(void);
void backend_execute(uint64_t handle);            // run a recorded command list
void backend_present(NvnTexture *tex);            // show a texture in the window
// The display's vsync for the frame pacer (vulkan/device.c): how much later (< 0: earlier) a frame handed over at t
// (plat_now_ns) should go to be queued half a vsync before one, and the vsync period, ns. false: not known, or a grid
// of `grid` ns is no whole number of vsyncs (no limit, 40 fps on 60 Hz): no phase to keep.
bool backend_vsync_offset(uint64_t t, uint64_t grid, int64_t *off, uint64_t *period);
void backend_texture_destroyed(NvnTexture *tex);
void backend_pool_written(uint64_t addr, uint64_t size);
