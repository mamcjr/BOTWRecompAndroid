#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include "../runtime/nvn/vulkan/panvk_cs_hangs.h"

int main(void) {
    // 1. Sync-lag settle defaults & env overrides
    assert(nvn_sync_lag_settle_frames(true, NULL) == 300);
    assert(nvn_sync_lag_settle_frames(true, "") == 300);
    assert(nvn_sync_lag_settle_frames(false, NULL) == 30);
    assert(nvn_sync_lag_settle_frames(false, "") == 30);
    assert(nvn_sync_lag_settle_frames(true, "60") == 60);
    assert(nvn_sync_lag_settle_frames(false, "300") == 300);
    assert(nvn_sync_lag_settle_frames(true, "0") == 0);
    assert(nvn_sync_lag_settle_frames(true, "-5") == 0);

    // 2. Driver tag sanitization
    char tag[64];
    panvk_cs_hang_sanitize_tag("FristOneRR v4.0.1\r\n", tag, sizeof tag);
    assert(strcmp(tag, "FristOneRR v4.0.1") == 0);
    panvk_cs_hang_sanitize_tag("", tag, sizeof tag);
    assert(strcmp(tag, "unknown") == 0);
    panvk_cs_hang_sanitize_tag(NULL, tag, sizeof tag);
    assert(strcmp(tag, "unknown") == 0);

    const char *path = "/tmp/test_panvk_cs_hangs.txt";
    remove(path);

    // 3. Missing file -> 0, not stale
    uint64_t hashes[16];
    bool stale = true;
    assert(panvk_cs_hangs_load(path, "FristOneRR v4.0.1 (Mesa 27.0.0)", hashes, 16, &stale) == 0);
    assert(!stale);

    // 4. Legacy unversioned file (from 0.8.1-beta / older) -> cleared as stale
    FILE *f = fopen(path, "w");
    assert(f != NULL);
    fprintf(f, "91f15278a9d167e3\n01af92572f680046\na23831e12022cf7e\n");
    fclose(f);
    assert(panvk_cs_hangs_load(path, "FristOneRR v4.0.1 (Mesa 27.0.0)", hashes, 16, &stale) == 0);
    assert(stale);
    assert(access(path, F_OK) != 0);

    // 5. Record under driver A and reload under driver A
    assert(panvk_cs_hangs_record(path, "Mesa 26.3.0 (faux123)", 0x91f15278a9d167e3ULL));
    assert(panvk_cs_hangs_record(path, "Mesa 26.3.0 (faux123)", 0xa23831e12022cf7eULL));
    assert(panvk_cs_hangs_load(path, "Mesa 26.3.0 (faux123)", hashes, 16, &stale) == 2);
    assert(!stale);
    assert(hashes[0] == 0x91f15278a9d167e3ULL);
    assert(hashes[1] == 0xa23831e12022cf7eULL);

    // 6. Upgrade to driver B -> stale cleared
    assert(panvk_cs_hangs_load(path, "FristOneRR v4.0.1 (Mesa 27.0.0)", hashes, 16, &stale) == 0);
    assert(stale);
    assert(access(path, F_OK) != 0);

    // 7. Record after driver change creates fresh header for driver B
    assert(panvk_cs_hangs_record(path, "FristOneRR v4.0.1 (Mesa 27.0.0)", 0x123456789abcdef0ULL));
    assert(panvk_cs_hangs_load(path, "FristOneRR v4.0.1 (Mesa 27.0.0)", hashes, 16, &stale) == 1);
    assert(!stale);
    assert(hashes[0] == 0x123456789abcdef0ULL);

    remove(path);
    printf("test_panvk_cs_hangs: ALL PASS\n");
    return 0;
}
