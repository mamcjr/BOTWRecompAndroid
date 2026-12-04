#include "system_cheat.h"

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

void cheat_system_init(CheatSystem *sys, uintptr_t code_base) {
    if (!sys) {
        return;
    }
    memset(sys, 0, sizeof(*sys));
    sys->code_base = code_base;
    sys->ready = false;
}

bool cheat_system_load_txt(CheatSystem *sys, const char *file_path) {
    if (!sys || !file_path || !*file_path) {
        return false;
    }

    FILE *fp = fopen(file_path, "r");
    if (!fp) {
        return false;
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

        /* Salin baris agar strtok tidak merusak string asli */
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

        /* Tipe 04000000: tulis 32-bit ke offset */
        if (op_code == 0x04000000ULL && tok2 && tok3) {
            uint64_t offset = 0;
            uint32_t value = 0;
            if (parse_hex_u64(tok2, &offset) && parse_hex_u32(tok3, &value)) {
                CheatInstruction *inst = &current->ops[current->op_count++];
                inst->type = CHEAT_OP_WRITE32;
                inst->offset = offset;
                inst->value = value;
            }
        } else {
            /* Blok kontrol/kondisional (seperti 8000..., 20000000) ditandai belum didukung */
            CheatInstruction *inst = &current->ops[current->op_count++];
            inst->type = CHEAT_OP_UNKNOWN;
            inst->offset = op_code;
            inst->value = 0;
        }
    }

    fclose(fp);
    sys->ready = (sys->count > 0);
    return sys->ready;
}

void cheat_system_set_enabled(CheatSystem *sys, size_t index, bool enabled) {
    if (!sys || index >= sys->count) {
        return;
    }
    sys->items[index].enabled = enabled;
}

bool cheat_system_toggle(CheatSystem *sys, size_t index) {
    if (!sys || index >= sys->count) {
        return false;
    }
    sys->items[index].enabled = !sys->items[index].enabled;
    return sys->items[index].enabled;
}

bool cheat_system_is_enabled(const CheatSystem *sys, size_t index) {
    if (!sys || index >= sys->count) {
        return false;
    }
    return sys->items[index].enabled;
}

void cheat_system_tick(CheatSystem *sys) {
    if (!sys || !sys->ready || sys->code_base == 0) {
        return;
    }

    for (size_t i = 0; i < sys->count; i++) {
        const CheatEntry *entry = &sys->items[i];
        if (!entry->enabled) {
            continue;
        }

        for (size_t j = 0; j < entry->op_count; j++) {
            const CheatInstruction *op = &entry->ops[j];
            if (op->type == CHEAT_OP_WRITE32) {
                /* Penulisan memori aktif akan dihubungkan setelah peta alamat/memori target dipastikan aman */
                (void)op->offset;
                (void)op->value;
            }
        }
    }
}
