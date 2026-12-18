// BC4 / BC5 blocks -> EAC R11 / RG11 (ETC2's one- and two-channel formats), for GPUs that sample ETC2 but not BC:
// every Mali. They were decoded on the CPU into R8 / RG8, twice their size (BC4 -> R8: ~86-101 MiB live on the Great
// Sky Island on a Mali-G68, docs/RESULTADOS-MALI.md); an EAC block is the same 8 bytes as a BC4 block.
#pragma once
#include <stdint.h>

// n BC4 blocks (8 bytes) -> n EAC R11 blocks (8 bytes). is_signed: BC4 SNORM -> EAC R11 SNORM.
void bc4_to_eac(const uint8_t *bc4, uint8_t *eac, uint64_t n, int is_signed);
// n BC5 blocks (16 bytes: red, then green) -> n EAC RG11 blocks (16 bytes, the same order)
void bc5_to_eac(const uint8_t *bc5, uint8_t *eac, uint64_t n, int is_signed);
// The palettes fitted so far (each (endpoints, kind of block) once: the log)
uint64_t bc_eac_fits(void);
// Of those, the ones the warm-up made (bc_eac_fits() - bc_eac_warm_fits(): the ones an upload had to wait for)
uint64_t bc_eac_warm_fits(void);

// Warm-up: once (later calls do nothing), one low-priority thread fills the palette caches, unsigned first, from
// cache/bc_eac_unorm.bin (relative to the working directory) when that file is good, else by fitting every palette and
// then writing the file; then the signed one the same way, cache/bc_eac_snorm.bin.
void bc_eac_warmup_start(void);
// 0 not started, 1 running, 2 done (a table was fitted), 3 done (both from their files)
int bc_eac_warm_state(void);
// While the state is 1: 1 the unsigned table, 2 the signed one (0 otherwise)
int bc_eac_warm_phase(void);

// The warm-up's steps, for the tests: all of it on this thread (true: both from their files), one table's file alone
// (true: ok), a table / a fit that bypasses the cache / a cache reset (not thread safe)
int bc_eac_warmup_run(const char *unsigned_path, const char *signed_path);
int bc_eac_cache_save(const char *path, int is_signed);
int bc_eac_cache_load(const char *path, int is_signed);
const uint64_t *bc_eac_table(int is_signed);
uint64_t bc_eac_fit_uncached(int r0, int r1, int is_signed, int kind);
void bc_eac_test_reset(void);
