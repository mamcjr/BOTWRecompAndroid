#include "cheat_system.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *trim_whitespace(char *str) {
    while (*str && isspace((unsigned char)*str)) {
        str++;
    }
    size_t len = strlen(str);
    while (len > 0 && isspace((unsigned char)str[len - 1])) {
        str[--len] = '\0';
    }
    return str;
}

static bool write_checked_u8(CheatManager *mgr, uint64_t offset, uint8_t val) {
    if (!mgr->ready || mgr->mem_base == 0 || mgr->mem_size == 0) {
        return false;
    }
    if (offset > mgr->mem_size || (mgr->mem_size - offset) < sizeof(uint8_t)) {
        return false;
    }
    volatile uint8_t *dst = (volatile uint8_t *)(mgr->mem_base + (uintptr_t)offset);
    *dst = val;
    return true;
}

static bool write_checked_u32(CheatManager *mgr, uint64_t offset, uint32_t val) {
    if (!mgr->ready || mgr->mem_base == 0 || mgr->mem_size == 0) {
        return false;
    }
    if (offset > mgr->mem_size || (mgr->mem_size - offset) < sizeof(uint32_t)) {
        return false;
    }
    volatile uint32_t *dst = (volatile uint32_t *)(mgr->mem_base + (uintptr_t)offset);
    *dst = val;
    return true;
}

void cheat_manager_init(CheatManager *mgr) {
    if (!mgr) return;
    memset(mgr, 0, sizeof(*mgr));
}

void cheat_manager_reset_state(CheatManager *mgr) {
    if (!mgr) return;
    for (size_t i = 0; i < mgr->count; i++) {
        for (size_t j = 0; j < mgr->entries[i].op_count; j++) {
            mgr->entries[i].ops[j].applied_once = false;
        }
    }
}

void cheat_manager_set_memory_region(CheatManager *mgr, uintptr_t base, size_t size) {
    if (!mgr) return;
    mgr->mem_base = base;
    mgr->mem_size = size;
    mgr->ready = (base != 0 && size > 0);
}

bool cheat_manager_load_txt(CheatManager *mgr, const char *filepath) {
    if (!mgr || !filepath) return false;

    FILE *fp = fopen(filepath, "r");
    if (!fp) {
        return false;
    }

    mgr->count = 0;
    CheatEntry *current = NULL;
    char line[512];

    while (fgets(line, sizeof(line), fp)) {
        /* Potong komentar di baris */
        char *comment_semi = strchr(line, ';');
        if (comment_semi) *comment_semi = '\0';
        char *comment_hash = strchr(line, '#');
        if (comment_hash) *comment_hash = '\0';

        char *p = trim_whitespace(line);
        if (*p == '\0') {
            continue;
        }

        /* Header blok [Nama Cheat] */
        if (*p == '[') {
            char *end_bracket = strchr(p + 1, ']');
            if (end_bracket && mgr->count < CHEAT_MAX_ENTRIES) {
                *end_bracket = '\0';
                char *name = trim_whitespace(p + 1);
                if (*name != '\0') {
                    current = &mgr->entries[mgr->count++];
                    memset(current, 0, sizeof(*current));
                    snprintf(current->name, CHEAT_MAX_NAME_LEN, "%s", name);
                    current->enabled = false; /* Default OFF demi keamanan */
                }
            }
            continue;
        }

        /* Baris instruksi di dalam blok cheat */
        if (!current || current->op_count >= CHEAT_MAX_OPS) {
            continue;
        }

        unsigned int op_code = 0;
        unsigned long long offset_val = 0;
        unsigned long long raw_val = 0;

        if (sscanf(p, "%x %llx %llx", &op_code, &offset_val, &raw_val) == 3) {
            CheatOp *op = &current->ops[current->op_count];
            if (op_code == 0x01 && raw_val <= 0xFFULL) {
                op->type = CHEAT_OP_WRITE_U8;
                op->offset = (uint64_t)offset_val;
                op->value_u32 = (uint32_t)raw_val;
                op->applied_once = false;
                current->op_count++;
            } else if (op_code == 0x04 && raw_val <= 0xFFFFFFFFULL) {
                op->type = CHEAT_OP_WRITE_U32;
                op->offset = (uint64_t)offset_val;
                op->value_u32 = (uint32_t)raw_val;
                op->applied_once = false;
                current->op_count++;
            }
        }
    }

    fclose(fp);
    return true;
}

bool cheat_manager_set_enabled(CheatManager *mgr, size_t index, bool enabled) {
    if (!mgr || index >= mgr->count) return false;
    mgr->entries[index].enabled = enabled;
    if (!enabled) {
        for (size_t j = 0; j < mgr->entries[index].op_count; j++) {
            mgr->entries[index].ops[j].applied_once = false;
        }
    }
    return true;
}

void cheat_manager_tick(CheatManager *mgr) {
    if (!mgr || !mgr->ready) return;

    for (size_t i = 0; i < mgr->count; i++) {
        CheatEntry *entry = &mgr->entries[i];
        if (!entry->enabled) continue;

        for (size_t j = 0; j < entry->op_count; j++) {
            CheatOp *op = &entry->ops[j];
            if (op->type == CHEAT_OP_WRITE_U8) {
                (void)write_checked_u8(mgr, op->offset, (uint8_t)(op->value_u32 & 0xFFU));
            } else if (op->type == CHEAT_OP_WRITE_U32) {
                (void)write_checked_u32(mgr, op->offset, op->value_u32);
            }
        }
    }
}
