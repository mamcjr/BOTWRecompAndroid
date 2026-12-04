#ifndef SYSTEM_CHEAT_H
#define SYSTEM_CHEAT_H

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CHEAT_MAX_ITEMS 64
#define CHEAT_MAX_NAME 128
#define CHEAT_MAX_LINES 32

typedef enum {
    CHEAT_OP_WRITE32 = 0, /* Contoh: 04000000 <offset> <value> */
    CHEAT_OP_UNKNOWN
} CheatOpType;

typedef struct {
    CheatOpType type;
    uint64_t offset;
    uint32_t value;
    uint32_t orig_value;
    bool has_orig;
    bool applied;
} CheatInstruction;

typedef struct {
    char name[CHEAT_MAX_NAME];
    bool enabled;
    CheatInstruction ops[CHEAT_MAX_LINES];
    size_t op_count;
} CheatEntry;

typedef struct {
    CheatEntry items[CHEAT_MAX_ITEMS];
    size_t count;
    uintptr_t code_base; /* Alamat dasar target memori/kode */
    bool ready;
    pthread_mutex_t lock;
    bool lock_initialized;
} CheatSystem;

void cheat_system_init(CheatSystem *sys, uintptr_t code_base);
void cheat_system_reset(CheatSystem *sys);
void cheat_system_set_code_base(CheatSystem *sys, uintptr_t code_base);
bool cheat_system_load_txt(CheatSystem *sys, const char *file_path);
void cheat_system_set_enabled(CheatSystem *sys, size_t index, bool enabled);
bool cheat_system_toggle(CheatSystem *sys, size_t index);
bool cheat_system_is_enabled(const CheatSystem *sys, size_t index);
size_t cheat_system_count(const CheatSystem *sys);
const char *cheat_system_get_name(const CheatSystem *sys, size_t index);
void cheat_system_tick(CheatSystem *sys); /* Dipanggil tiap frame/loop saat game jalan */

#ifdef __cplusplus
}
#endif

#endif /* SYSTEM_CHEAT_H */
