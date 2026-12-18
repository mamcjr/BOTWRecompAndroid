// runtime/services/romfs_overlay.h on the PC: the binary search for the overlay holding an offset, against the walk it
// replaced (services/fs.c romfs_read before 15/12/2026), on made-up layouts like rom_index's - files one after
// another at 16-byte steps, empty ones (sharing their start with the next), the extended tables in between - at every
// offset near every edge and at random ones. gcc -O2 -Iruntime/services tools/test_romfs_overlay.c && ./a.out
#include <stdio.h>
#include <stdlib.h>

#include "romfs_overlay.h"

static int walk(const Overlay *ov, int n, uint64_t o) {  // (as it was)
    int i = 0;
    while (i < n && !(o >= ov[i].start && o < ov[i].start + ((ov[i].size + 0xF) & ~0xFull))) i++;
    return i == n ? -1 : i;
}

int main(void) {
    int fails = 0;
    uint64_t checks = 0;
    uint32_t rng = 7;
#define RND() (rng = rng * 1103515245 + 12345, rng >> 8)
    for (int layout = 0; layout < 400; layout++) {
        int n = 1 + RND() % (layout < 200 ? 40 : 3000);
        Overlay *ov = calloc((size_t)n, sizeof *ov);
        uint64_t at = (0x1000000ull + RND()) & ~0xFull;
        for (int i = 0; i < n; i++) {
            uint32_t k = RND() % 10;
            uint64_t size = k == 0 ? 0 : k == 1 ? 1 + RND() % 15 : k == 2 ? 16 * (1 + RND() % 4) : RND() % 200000;
            ov[i].start = at;
            ov[i].size = size;
            at = (at + size + 0xF) & ~0xFull;
        }
        for (int i = 0; i < n; i++) {  // (every edge, and around it)
            uint64_t e[4] = {ov[i].start, romfs_overlay_end(&ov[i]), ov[i].start + ov[i].size, ov[i].start + (ov[i].size ? ov[i].size - 1 : 0)};
            for (int j = 0; j < 4; j++)
                for (int64_t d = -2; d <= 2; d++) {
                    uint64_t o = e[j] + (uint64_t)d;
                    int a = walk(ov, n, o), b = romfs_overlay_at(ov, n, o);
                    checks++;
                    if (a != b && fails++ < 10) printf("FAIL layout %d offset %#llx: walk %d, search %d\n", layout, (unsigned long long)o, a, b);
                }
        }
        for (int r = 0; r < 2000; r++) {
            uint64_t hi = RND(), lo = RND();
            uint64_t o = ov[0].start - 64 + ((hi << 8 ^ lo) % (at - ov[0].start + 128));
            int a = walk(ov, n, o), b = romfs_overlay_at(ov, n, o);
            checks++;
            if (a != b && fails++ < 10) printf("FAIL layout %d offset %#llx: walk %d, search %d\n", layout, (unsigned long long)o, a, b);
        }
        free(ov);
    }
    printf("test_romfs_overlay: %llu offsets, %s\n", (unsigned long long)checks, fails ? "FAILED" : "all the same as the walk");
    return fails != 0;
}
