// The touch controls' item icons by name (ui/touch_controls.mm item_icon): a fixed number of entries and of image
// bytes, the least recently drawn one replaced first - never one asked for in the frame being built, which may be on
// the screen. A miss loads only into an entry that will keep the result: with no entry free and none that can go, the
// caller draws its fixed icon and asks again next frame (no read, no upload). An item the RomFS doesn't have, or can't
// be decoded, stays a miss until the RomFS is mounted again (gen); a failure that may pass (the RomFS not open yet, an
// upload that failed) is tried again later, a second apart and then more slowly. Before this (until 15/12/2026) the
// cache kept the first 64 names and every later one was read, decoded and uploaded again each frame it was drawn,
// none of those images ever freed - until ImGui's descriptor pool ran out.
// Plain C++ with callbacks, no Vulkan: tools/test_icon_cache.cpp runs it on the PC.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { ICON_CACHE_MAX = 48 };
enum { ICON_EMPTY, ICON_OK, ICON_ABSENT, ICON_RETRY };

struct IconEntry {
    char name[64];
    uint64_t tex;       // (an ImTextureID; ICON_OK only)
    uint64_t bytes;
    uint64_t used;      // the frame it was last asked for
    uint64_t retry_at;  // (ICON_RETRY) when to load again, ms
    uint32_t tries;
    uint8_t state;
};

struct IconLoad {
    int result;  // ICON_OK, ICON_ABSENT (not there, or not an icon: not again for this mount), ICON_RETRY
    uint64_t tex, bytes;
};

struct IconStats {
    uint64_t asks, hits, misses, loads, ok, absent, retry, evicted, no_slot, invalidated;
};

struct IconCache {
    IconEntry e[ICON_CACHE_MAX];
    int n, cap;          // cap: at most ICON_CACHE_MAX (0: ICON_CACHE_MAX)
    uint64_t bytes, max_bytes;  // (max_bytes 0: no byte limit)
    uint32_t gen;        // the RomFS mount the entries belong to
    IconStats st;
};

typedef IconLoad (*IconLoadFn)(void *ctx, const char *name);
typedef void (*IconDropFn)(void *ctx, uint64_t tex);

static inline void icon_cache_remove(IconCache *c, int i, IconDropFn drop, void *ctx) {
    IconEntry *x = &c->e[i];
    if (x->state == ICON_OK && x->tex) {
        drop(ctx, x->tex);
        c->bytes -= x->bytes;
    }
    c->e[i] = c->e[--c->n];
}

static inline void icon_cache_clear(IconCache *c, IconDropFn drop, void *ctx) {
    while (c->n) icon_cache_remove(c, c->n - 1, drop, ctx);
}

// The entry to give up: the least recently asked for, not asked for in this frame (-1: none)
static inline int icon_cache_victim(const IconCache *c, uint64_t frame) {
    int v = -1;
    for (int i = 0; i < c->n; i++)
        if (c->e[i].used != frame && (v < 0 || c->e[i].used < c->e[v].used)) v = i;
    return v;
}

static inline uint64_t icon_cache_get(IconCache *c, const char *name, uint64_t frame, uint64_t now_ms, uint32_t gen,
                                      IconLoadFn load, IconDropFn drop, void *ctx) {
    if (!name || !name[0]) return 0;
    c->st.asks++;
    if (gen != c->gen) {  // (mounted again: other files, other mods)
        if (c->n) c->st.invalidated++;
        icon_cache_clear(c, drop, ctx);
        c->gen = gen;
    }
    int cap = c->cap > 0 && c->cap < ICON_CACHE_MAX ? c->cap : ICON_CACHE_MAX;
    IconEntry *x = NULL;
    for (int i = 0; i < c->n; i++)
        if (!strcmp(c->e[i].name, name)) { x = &c->e[i]; break; }
    if (x) {
        x->used = frame;
        if (x->state == ICON_OK) { c->st.hits++; return x->tex; }
        if (x->state == ICON_ABSENT || now_ms < x->retry_at) { c->st.hits++; return 0; }
    } else {
        c->st.misses++;
        while (c->n >= cap) {  // (a smaller cap than entries: LARECOMP_ICON_CAP set mid-run - never, but safe)
            int v = icon_cache_victim(c, frame);
            if (v < 0) { c->st.no_slot++; return 0; }
            icon_cache_remove(c, v, drop, ctx);
            c->st.evicted++;
        }
        x = &c->e[c->n++];
        memset(x, 0, sizeof *x);
        snprintf(x->name, sizeof x->name, "%s", name);
        x->state = ICON_RETRY;
        x->used = frame;
    }
    c->st.loads++;
    IconLoad r = load(ctx, name);
    if (r.result == ICON_OK && r.tex) {
        x->state = ICON_OK, x->tex = r.tex, x->bytes = r.bytes, x->tries = 0;
        c->bytes += r.bytes;
        c->st.ok++;
        uint64_t tex = r.tex;  // (x may move below)
        while (c->max_bytes && c->bytes > c->max_bytes) {
            int v = icon_cache_victim(c, frame);
            if (v < 0) break;
            icon_cache_remove(c, v, drop, ctx);
            c->st.evicted++;
        }
        return tex;
    }
    if (r.result == ICON_ABSENT) {
        x->state = ICON_ABSENT;
        c->st.absent++;
        return 0;
    }
    x->state = ICON_RETRY;
    uint32_t k = x->tries < 4 ? x->tries : 4;
    x->tries++;
    x->retry_at = now_ms + (1000ull << k);  // (1, 2, 4, 8, then every 16 s)
    c->st.retry++;
    return 0;
}
