#ifndef BOTWRECOMP_CHEAT_SYSTEM_H
#define BOTWRECOMP_CHEAT_SYSTEM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CHEAT_MAX_NAME_LEN 128
#define CHEAT_MAX_ENTRIES  64
#define CHEAT_MAX_OPS      256

typedef enum {
    CHEAT_OP_WRITE_U8 = 1,
    CHEAT_OP_WRITE_U32 = 4
} CheatOpType;

typedef struct {
    CheatOpType type;
    uint64_t offset;     /* Offset relatif terhadap base memori target */
    uint32_t value_u32;  /* Nilai yang akan ditulis (dipakai sesuai type) */
    bool applied_once;   /* Penanda jika nanti dipakai untuk mode sekali jalan */
} CheatOp;

typedef struct {
    char name[CHEAT_MAX_NAME_LEN];
    bool enabled;
    size_t op_count;
    CheatOp ops[CHEAT_MAX_OPS];
} CheatEntry;

typedef struct {
    size_t count;
    CheatEntry entries[CHEAT_MAX_ENTRIES];
    uintptr_t mem_base;  /* Alamat dasar ruang memori target */
    size_t mem_size;     /* Ukuran valid ruang memori target (untuk bounds check) */
    bool ready;
} CheatManager;

/* Inisialisasi & pembersihan */
void cheat_manager_init(CheatManager *mgr);
void cheat_manager_reset_state(CheatManager *mgr);

/* Atur ruang memori target yang valid (wajib dicek sebelum menulis) */
void cheat_manager_set_memory_region(CheatManager *mgr, uintptr_t base, size_t size);

/* Baca dan parse file .txt; mengembalikan true jika file terbaca tanpa fatal error */
bool cheat_manager_load_txt(CheatManager *mgr, const char *filepath);

/* Aktifkan / nonaktifkan cheat berdasarkan index */
bool cheat_manager_set_enabled(CheatManager *mgr, size_t index, bool enabled);

/* Jalankan cheat aktif pada titik tick/frame yang aman */
void cheat_manager_tick(CheatManager *mgr);

#ifdef __cplusplus
}
#endif

#endif /* BOTWRECOMP_CHEAT_SYSTEM_H */
