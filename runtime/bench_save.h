// The benchmark's own save (Video > Benchmark), made on the phone: a new game's save, each flag at the value the player's
// own game files give it, plus the few a short list sets (assets/benchmark/save.txt, in the APK). Nothing of the player's
// saves is read, and the APK carries no game data. C11, libc + botw_formats; tools/test_bench_save.c. Game 1.9.0.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BENCH_SAVE_VERSION 0x4730u  // the header's first word in 1.9.0's saves

typedef uint8_t *(*BenchRomRead)(void *ud, const char *path, size_t *n);  // a RomFS file, malloc'd

// Makes <dir>/save_0 (which must not exist) with option.sav and one slot. list: the list's text. now: the time the slot
// says it was saved at. false: nothing usable was made, the reason in why.
bool bench_save_make(const char *list, BenchRomRead read, void *ud, const char *dir, uint64_t now, char *why, size_t nwhy);
