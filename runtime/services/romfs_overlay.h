// The RomFS image past its end, with mods (services/fs.c romfs_read): the replacement and added files and the
// extended tables, one after another, each from its start to its size rounded up to 16 bytes, in order of start
// (rom_index and add_new_files append them so). The one holding image offset o: a binary search - before 15/12/2026 a
// walk from the first one for each piece of each read. tools/test_romfs_overlay.c checks it against that walk.
#pragma once
#include <stdint.h>

// raw: a mod's uncompressed file served as the Yaz0 the game asks for (its size before wrapping; 0: as it is) - yaz0_read
typedef struct { uint64_t start, size; char *path; int fd; const uint8_t *mem; uint64_t raw; } Overlay;

static inline uint64_t romfs_overlay_end(const Overlay *v) { return v->start + ((v->size + 0xF) & ~0xFull); }

// The overlay that holds offset o (-1: none - in the gaps, or past the last)
static inline int romfs_overlay_at(const Overlay *ov, int n, uint64_t o) {
    int lo = 0, hi = n - 1, last = -1;
    while (lo <= hi) {  // (the last one starting at or before o: an empty one can share its start with the next only)
        int mid = lo + (hi - lo) / 2;
        if (ov[mid].start <= o) last = mid, lo = mid + 1;
        else hi = mid - 1;
    }
    return last >= 0 && o < romfs_overlay_end(&ov[last]) ? last : -1;
}
