// Driver-versioned PanVK compute shader hanglist and sync-lag settle policy.
// Pure helpers kept in a standalone header so host unit tests can verify them under ASan/UBSan.
#ifndef PANVK_CS_HANGS_H
#define PANVK_CS_HANGS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PANVK_CS_HANG_HDR_PREFIX "# driver: "

// Sync-lag post-load settle window (frames):
// GPUs without host heap import (Mali/PanVK/Xclipse/Maleoon: gcopy_mode) copy GPU write-backs and
// shader global memory through the CPU and finish BOTW's post-load black fade-in ~200-250 frames
// after the first 3D scene frame. Turning sync lag on at 30 frames made the CPU read stale water
// colour write-backs, leaving lakes/oceans milky white for the whole session (Redmi Note 12 Pro+,
// Lake Akkala A/B 2026-12-17). Keep 30 on heap-import GPUs (Adreno/Turnip, #465), 300 otherwise.
static inline int nvn_sync_lag_settle_frames(bool gcopy_mode, const char *env_val) {
    if (env_val && *env_val) {
        int v = atoi(env_val);
        return v >= 0 ? v : 0;
    }
    return gcopy_mode ? 300 : 30;
}

static inline void panvk_cs_hang_sanitize_tag(const char *src, char *dst, size_t cap) {
    if (!cap) return;
    if (!src || !*src) {
        snprintf(dst, cap, "unknown");
        return;
    }
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        dst[j++] = (c == '\r' || c == '\n') ? ' ' : (char)c;
    }
    while (j > 0 && dst[j - 1] == ' ') j--;
    dst[j] = '\0';
    if (!j) snprintf(dst, cap, "unknown");
}

static inline bool panvk_cs_hang_header_matches(const char *first_line, const char *driver_tag) {
    size_t plen = strlen(PANVK_CS_HANG_HDR_PREFIX);
    if (!first_line || strncmp(first_line, PANVK_CS_HANG_HDR_PREFIX, plen) != 0) return false;
    char got[256], want[256];
    panvk_cs_hang_sanitize_tag(first_line + plen, got, sizeof got);
    panvk_cs_hang_sanitize_tag(driver_tag, want, sizeof want);
    return strcmp(got, want) == 0;
}

// Loads cached compute shader hang hashes for `driver_tag`.
// If the file exists with a missing (legacy) or mismatched driver header, truncates/removes it
// so an upgraded PanVK driver (e.g. Mesa 26.3 -> Mesa 27.0) retries previously blocked shaders.
static inline int panvk_cs_hangs_load(const char *path, const char *driver_tag,
                                      uint64_t *out, int max_out, bool *stale_cleared) {
    if (stale_cleared) *stale_cleared = false;
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[320];
    if (!fgets(line, sizeof line, f)) {
        fclose(f);
        return 0;
    }
    if (!panvk_cs_hang_header_matches(line, driver_tag)) {
        fclose(f);
        remove(path);
        if (stale_cleared) *stale_cleared = true;
        return 0;
    }
    int n = 0;
    while (n < max_out && fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
        char *end = NULL;
        uint64_t h = strtoull(line, &end, 16);
        if (h && end != line) out[n++] = h;
    }
    fclose(f);
    return n;
}

// Records a newly hung compute shader hash under `driver_tag`.
// Rewrites the header if the file does not exist or belongs to another driver.
static inline bool panvk_cs_hangs_record(const char *path, const char *driver_tag, uint64_t hash) {
    if (!hash) return false;
    char tag[256];
    panvk_cs_hang_sanitize_tag(driver_tag, tag, sizeof tag);
    bool has_header = false;
    FILE *rf = fopen(path, "r");
    if (rf) {
        char line[320];
        if (fgets(line, sizeof line, rf)) has_header = panvk_cs_hang_header_matches(line, tag);
        fclose(rf);
    }
    FILE *wf = fopen(path, has_header ? "a" : "w");
    if (!wf) return false;
    if (!has_header) fprintf(wf, "%s%s\n", PANVK_CS_HANG_HDR_PREFIX, tag);
    fprintf(wf, "%016llx\n", (unsigned long long)hash);
    fclose(wf);
    return true;
}

#endif
