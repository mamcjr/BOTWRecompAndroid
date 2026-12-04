#include "system_cheat.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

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

static bool parse_hex_u64(const char *token, uint64_t *out) {
    if (!token || !*token || !out) {
        return false;
    }
    char *endptr = NULL;
    unsigned long long val = strtoull(token, &endptr, 16);
    if (endptr == token || *endptr != '\0') {
        return false;
    }
    *out = (uint64_t)val;
    return true;
}

static bool parse_hex_u32(const char *token, uint32_t *out) {
    if (!token || !*token || !out) {
        return false;
    }
    char *endptr = NULL;
    unsigned long val = strtoul(token, &endptr, 16);
    if (endptr == token || *endptr != '\0') {
        return false;
    }
    *out = (uint32_t)val;
    return true;
}

static bool write_u32_safe(uintptr_t addr, uint32_t val, uint32_t *out_prev) {
    if (addr == 0) {
        return false;
    }

    long page_size_l = sysconf(_SC_PAGESIZE);
    if (page_size_l <= 0) {
        return false;
    }
    uintptr_t page_size = (uintptr_t)page_size_l;
    uintptr_t page_start = addr & ~(page_size - 1);
    uintptr_t page_end = ((addr + sizeof(uint32_t) - 1) & ~(page_size - 1)) + page_size;
    size_t prot_len = (size_t)(page_end - page_start);

    /* Ubah proteksi halaman menjadi RWX/RW agar aman ditulis */
    int prot_changed = mprotect((void *)page_start, prot_len, PROT_READ | PROT_WRITE | PROT_EXEC);
    if (prot_changed != 0) {
        prot_changed = mprotect((void *)page_start, prot_len, PROT_READ | PROT_WRITE);
    }

    volatile uint32_t *target = (volatile uint32_t *)addr;
    if (out_prev) {
        *out_prev = *target;
    }
    *target = val;

#if defined(__aarch64__) || defined(__arm__)
    __builtin___clear_cache((char *)addr, (char *)(addr + sizeof(uint32_t)));
#endif

    if (prot_changed == 0) {
        /* Kembalikan ke RX secara umum untuk area kode */
        (void)mprotect((void *)page_start, prot_len, PROT_READ | PROT_EXEC);
    }

    return true;
}

static void revert_instruction(uintptr_t code_base, CheatInstruction *op) {
    if (!op || op->type != CHEAT_OP_WRITE32 || !op->applied) {
        return;
    }
    if (op->has_orig && code_base != 0) {
        uintptr_t addr = code_base + (uintptr_t)op->offset;
        (void)write_u32_safe(addr, op->orig_value, NULL);
    }
    op->applied = false;
}

void cheat_system_init(CheatSystem *sys, uintptr_t code_base) {
    if (!sys) {
        return;
    }
    bool had_lock = sys->lock_initialized;
    pthread_mutex_t existing_lock = sys->lock;

    memset(sys, 0, sizeof(*sys));
    sys->code_base = code_base;
    sys->ready = false;

    if (had_lock) {
        sys->lock = existing_lock;
        sys->lock_initialized = true;
    } else if (pthread_mutex_init(&sys->lock, NULL) == 0) {
        sys->lock_initialized = true;
    }
}

void cheat_system_reset(CheatSystem *sys) {
    if (!sys) {
        return;
    }
    if (sys->lock_initialized) {
        pthread_mutex_lock(&sys->lock);
    }
    for (size_t i = 0; i < sys->count; i++) {
        CheatEntry *entry = &sys->items[i];
        entry->enabled = false;
        for (size_t j = 0; j < entry->op_count; j++) {
            entry->ops[j].applied = false;
            entry->ops[j].has_orig = false;
            entry->ops[j].orig_value = 0;
        }
    }
    sys->code_base = 0;
    if (sys->lock_initialized) {
        pthread_mutex_unlock(&sys->lock);
    }
}

void cheat_system_set_code_base(CheatSystem *sys, uintptr_t code_base) {
    if (!sys) {
        return;
    }
    if (sys->lock_initialized) {
        pthread_mutex_lock(&sys->lock);
    }
    sys->code_base = code_base;
    if (sys->lock_initialized) {
        pthread_mutex_unlock(&sys->lock);
    }
}

bool cheat_system_load_txt(CheatSystem *sys, const char *file_path) {
    if (!sys || !file_path || !*file_path) {
        return false;
    }

    FILE *fp = fopen(file_path, "r");
    if (!fp) {
        return false;
    }

    if (sys->lock_initialized) {
        pthread_mutex_lock(&sys->lock);
    }

    sys->count = 0;
    sys->ready = false;

    char line[512];
    CheatEntry *current = NULL;

    while (fgets(line, sizeof(line), fp) != NULL) {
        char *trimmed = trim_whitespace(line);
        if (*trimmed == '\0' || *trimmed == '#' || *trimmed == ';') {
            continue;
        }

        size_t tlen = strlen(trimmed);
        if (tlen >= 3 && trimmed[0] == '[' && trimmed[tlen - 1] == ']') {
            if (sys->count >= CHEAT_MAX_ITEMS) {
                break;
            }
            trimmed[tlen - 1] = '\0';
            char *name = trim_whitespace(trimmed + 1);

            current = &sys->items[sys->count++];
            memset(current, 0, sizeof(*current));
            snprintf(current->name, CHEAT_MAX_NAME, "%s", (*name) ? name : "Unnamed Cheat");
            current->enabled = false;
            current->op_count = 0;
            continue;
        }

        if (!current || current->op_count >= CHEAT_MAX_LINES) {
            continue;
        }

        char buf[512];
        snprintf(buf, sizeof(buf), "%s", trimmed);

        char *tok1 = strtok(buf, " \t");
        char *tok2 = strtok(NULL, " \t");
        char *tok3 = strtok(NULL, " \t");

        if (!tok1) {
            continue;
        }

        uint64_t op_code = 0;
        if (!parse_hex_u64(tok1, &op_code)) {
            continue;
        }

        if (op_code == 0x04000000ULL && tok2 && tok3) {
            uint64_t offset = 0;
            uint32_t value = 0;
            if (parse_hex_u64(tok2, &offset) && parse_hex_u32(tok3, &value)) {
                CheatInstruction *inst = &current->ops[current->op_count++];
                inst->type = CHEAT_OP_WRITE32;
                inst->offset = offset;
                inst->value = value;
                inst->orig_value = 0;
                inst->has_orig = false;
                inst->applied = false;
            }
        } else {
            CheatInstruction *inst = &current->ops[current->op_count++];
            inst->type = CHEAT_OP_UNKNOWN;
            inst->offset = op_code;
            inst->value = 0;
            inst->orig_value = 0;
            inst->has_orig = false;
            inst->applied = false;
        }
    }

    fclose(fp);
    sys->ready = (sys->count > 0);

    if (sys->lock_initialized) {
        pthread_mutex_unlock(&sys->lock);
    }
    return sys->ready;
}

void cheat_system_set_enabled(CheatSystem *sys, size_t index, bool enabled) {
    if (!sys || index >= sys->count) {
        return;
    }
    if (sys->lock_initialized) {
        pthread_mutex_lock(&sys->lock);
    }
    CheatEntry *entry = &sys->items[index];
    entry->enabled = enabled;
    if (!enabled) {
        for (size_t j = 0; j < entry->op_count; j++) {
            revert_instruction(sys->code_base, &entry->ops[j]);
        }
    }
    if (sys->lock_initialized) {
        pthread_mutex_unlock(&sys->lock);
    }
}

bool cheat_system_toggle(CheatSystem *sys, size_t index) {
    if (!sys || index >= sys->count) {
        return false;
    }
    if (sys->lock_initialized) {
        pthread_mutex_lock(&sys->lock);
    }
    CheatEntry *entry = &sys->items[index];
    entry->enabled = !entry->enabled;
    bool next_state = entry->enabled;
    if (!next_state) {
        for (size_t j = 0; j < entry->op_count; j++) {
            revert_instruction(sys->code_base, &entry->ops[j]);
        }
    }
    if (sys->lock_initialized) {
        pthread_mutex_unlock(&sys->lock);
    }
    return next_state;
}

bool cheat_system_is_enabled(const CheatSystem *sys, size_t index) {
    if (!sys || !sys->ready || index >= sys->count) {
        return false;
    }
    return sys->items[index].enabled;
}

size_t cheat_system_count(const CheatSystem *sys) {
    if (!sys || !sys->ready) {
        return 0;
    }
    return sys->count;
}

const char *cheat_system_get_name(const CheatSystem *sys, size_t index) {
    if (!sys || !sys->ready || index >= sys->count) {
        return "";
    }
    return sys->items[index].name;
}

void cheat_system_tick(CheatSystem *sys) {
    if (!sys) {
        return;
    }
    if (sys->lock_initialized) {
        pthread_mutex_lock(&sys->lock);
    }

    if (!sys->ready || sys->code_base == 0) {
        if (sys->lock_initialized) {
            pthread_mutex_unlock(&sys->lock);
        }
        return;
    }

    for (size_t i = 0; i < sys->count; i++) {
        CheatEntry *entry = &sys->items[i];
        if (!entry->enabled) {
            continue;
        }

        for (size_t j = 0; j < entry->op_count; j++) {
            CheatInstruction *op = &entry->ops[j];
            if (op->type != CHEAT_OP_WRITE32) {
                continue;
            }

            uintptr_t addr = sys->code_base + (uintptr_t)op->offset;
            uint32_t prev_val = 0;
            if (write_u32_safe(addr, op->value, &prev_val)) {
                if (!op->has_orig) {
                    op->orig_value = prev_val;
                    op->has_orig = true;
                }
                op->applied = true;
            }
        }
    }

    if (sys->lock_initialized) {
        pthread_mutex_unlock(&sys->lock);
    }
}
