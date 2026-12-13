// Regression test for runtime/platform/thread_name.h thread naming helper.
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../runtime/platform/thread_name.h"

#if defined(__linux__) || defined(__ANDROID__)
#include <sys/prctl.h>
static void read_self_name(char *buf, size_t n) {
    memset(buf, 0, n);
    assert(prctl(PR_GET_NAME, (unsigned long)buf, 0, 0, 0) == 0);
}
#endif

int main(void) {
    // NULL and empty strings must be safe no-ops.
    plat_set_thread_name(NULL);
    plat_set_thread_name("");
    plat_set_thread_name_fmt(NULL);
    plat_set_thread_name_fmt("");

    plat_set_thread_name("vk-render");
#if defined(__linux__) || defined(__ANDROID__)
    char comm[32];
    read_self_name(comm, sizeof comm);
    assert(strcmp(comm, "vk-render") == 0);
#endif

    // Names longer than 15 bytes are cleanly truncated to 15 chars + NUL.
    plat_set_thread_name("very-long-thread-name-exceeding-limit");
#if defined(__linux__) || defined(__ANDROID__)
    read_self_name(comm, sizeof comm);
    assert(strlen(comm) == 15);
    assert(strcmp(comm, "very-long-threa") == 0);
#endif

    plat_set_thread_name_fmt("hos-c%d-t%llu", 2, 123ull);
#if defined(__linux__) || defined(__ANDROID__)
    read_self_name(comm, sizeof comm);
    assert(strcmp(comm, "hos-c2-t123") == 0);
#endif

    puts("PASS: thread_name.h safety, truncation, and kernel comm verification");
    return 0;
}
