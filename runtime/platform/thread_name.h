// Portable thread naming helper (Linux/Android PR_SET_NAME, Apple pthread_setname_np).
#pragma once

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#if defined(__linux__) || defined(__ANDROID__)
#include <sys/prctl.h>
#elif defined(__APPLE__)
#include <pthread.h>
#endif

// Kernel thread names on Linux/Android/macOS are capped at 15 chars plus NUL.
static inline void plat_set_thread_name(const char *name) {
    if (!name || !*name) return;
    char buf[16];
    size_t i = 0;
    for (; i < sizeof(buf) - 1 && name[i]; i++) buf[i] = name[i];
    buf[i] = '\0';
#if defined(__linux__) || defined(__ANDROID__)
    prctl(PR_SET_NAME, (unsigned long)buf, 0, 0, 0);
#elif defined(__APPLE__)
    pthread_setname_np(buf);
#endif
}

static inline void plat_set_thread_name_fmt(const char *fmt, ...) {
    if (!fmt || !*fmt) return;
    char buf[16];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    plat_set_thread_name(buf);
}
