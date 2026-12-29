// See bench_save.h. The save's format, as coop_save.h has it: u32 version, u32 0xffffffff, u32 1, then pairs {u32
// crc32(flag name), u32 value} sorted by crc, an array or a string repeating its crc for each word, then u32 0xffffffff.
// Which flags each file holds and what a new game gives them: Pack/Bootup.pack, GameData/savedataformat.ssarc and
// gamedata.ssarc. A new game's own save differs from the files' values in some 40 of its 43672 flags.
//
// The list (assets/benchmark/save.txt): "# ..." comments, [<file>.sav] and then <flag> = <value>, <flag>[<n>] = <value>
// for an element of an array; a value is a whole number, a number with a point, or "text".
#include "bench_save.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "botw_formats.h"

enum { T_BOOL, T_S32, T_F32, T_STR32, T_STR64, T_STR256, T_VEC2, T_VEC3, T_VEC4, NTYPES };
static const uint32_t WORDS[NTYPES] = {1, 1, 1, 8, 16, 64, 2, 3, 4};  // the pairs of one element
static const char *const TYPE_KEYS[NTYPES] = {"bool", "s32", "f32", "string", "string64", "string256", "vector2f", "vector3f", "vector4f"};
#define PAIRS_MAX (1u << 19)

typedef struct { uint32_t crc, type, count, first; uint32_t *v; } Flag;  // count: its pairs; v: their values
typedef struct { const char *name; Flag *flag; uint32_t n, cap, npair; } File;

static bool fail(char *why, size_t n, const char *fmt, const char *a) {
    if (why && n) snprintf(why, n, fmt, a);
    return false;
}

static int by_crc(const void *a, const void *b) {
    uint32_t x = ((const Flag *)a)->crc, y = ((const Flag *)b)->crc;
    return x < y ? -1 : x > y;
}
static Flag *find(const File *f, uint32_t crc) {
    Flag k = {.crc = crc};
    return f->n ? bsearch(&k, f->flag, f->n, sizeof k, by_crc) : NULL;
}

static bool add(File *f, const char *name) {
    if (f->n == f->cap) {
        uint32_t c = f->cap ? f->cap * 2 : 1024;
        Flag *p = c <= PAIRS_MAX ? realloc(f->flag, c * sizeof *p) : NULL;
        if (!p) return false;
        f->flag = p, f->cap = c;
    }
    f->flag[f->n++] = (Flag){.crc = botw_name_hash(name)};
    return true;
}

// One element's starting value (a vector: its numbers, wrapped in one more array in some files)
static void element(BymlNode *v, uint32_t type, uint32_t *out) {
    while (v->type == BYML_ARRAY && v->v.arr.n == 1 && v->v.arr.items[0].type == BYML_ARRAY) v = &v->v.arr.items[0];
    if (v->type == BYML_ARRAY) {
        for (int i = 0; type >= T_VEC2 && i < v->v.arr.n && (uint32_t)i < WORDS[type]; i++) element(&v->v.arr.items[i], T_F32, out + i);
        return;
    }
    switch (v->type) {
    case BYML_INT: *out = (uint32_t)v->v.i; break;
    case BYML_UINT: *out = v->v.u; break;
    case BYML_FLOAT: memcpy(out, &v->v.f, 4); break;
    case BYML_BOOL: *out = v->v.b; break;
    case BYML_STRING:
        if (type >= T_STR32 && type <= T_STR256) {
            size_t n = strlen(v->v.str), max = WORDS[type] * 4 - 1;
            memcpy(out, v->v.str, n < max ? n : max);
        }
        break;
    default: break;
    }
    if (type == T_BOOL) *out &= 1;  // (the bits above: when the game resets the flag)
}

// bgdata: {"<type>[_array]_data": [{DataName, InitValue, ...}]}
static bool take_values(File *files, int nfiles, BymlNode *root) {
    if (root->type != BYML_HASH) return true;
    for (int h = 0; h < root->v.hash.n; h++) {
        const char *key = root->v.hash.items[h].key;
        BymlNode *list = &root->v.hash.items[h].val;
        uint32_t type = 0;
        bool array = false;
        for (; type < NTYPES; type++) {
            size_t n = strlen(TYPE_KEYS[type]);
            if (strncmp(key, TYPE_KEYS[type], n)) continue;
            if ((array = !strcmp(key + n, "_array_data")) || !strcmp(key + n, "_data")) break;
        }
        if (type == NTYPES || list->type != BYML_ARRAY) continue;
        for (int i = 0; i < list->v.arr.n; i++) {
            BymlNode *e = &list->v.arr.items[i], *name = byml_hash_get(e, "DataName"), *init = byml_hash_get(e, "InitValue");
            if (!name || name->type != BYML_STRING || !init) continue;
            if (array) init = byml_hash_get(byml_arr_at(init, 0), "Values");
            if (!init || (array && init->type != BYML_ARRAY)) continue;
            uint32_t crc = botw_name_hash(name->v.str), elems = array ? (uint32_t)init->v.arr.n : 1;
            for (int k = 0; k < nfiles; k++) {
                Flag *f = find(&files[k], crc);
                if (!f || f->count || !elems || elems > PAIRS_MAX / WORDS[type]) continue;
                f->type = type, f->count = elems * WORDS[type];
                if (!(f->v = calloc(f->count, 4))) return false;
                for (uint32_t j = 0; j < elems; j++) element(array ? &init->v.arr.items[j] : init, type, f->v + j * WORDS[type]);
            }
        }
    }
    return true;
}

static bool read_format(BenchRomRead read, void *ud, File *files, int nfiles, char *why, size_t nwhy) {
    size_t nboot = 0, ngd = 0, nsv = 0;
    uint8_t *boot = read(ud, "Pack/Bootup.pack", &nboot), *gd = NULL, *sv = NULL;
    SarcArchive ab = {0}, ag = {0}, as = {0};
    bool ok = false;
    if (!boot || !sarc_read(boot, nboot, false, &ab)) { fail(why, nwhy, "the game's Pack/Bootup.pack can't be read%s", ""); goto out; }
    SarcFile *fg = sarc_find(&ab, "GameData/gamedata.ssarc"), *fs = sarc_find(&ab, "GameData/savedataformat.ssarc");
    if (fg) gd = yaz0_decompress(fg->data, fg->size, &ngd);
    if (fs) sv = yaz0_decompress(fs->data, fs->size, &nsv);
    if (!gd || !sv || !sarc_read(gd, ngd, false, &ag) || !sarc_read(sv, nsv, false, &as)) {
        fail(why, nwhy, "no GameData in the game's Bootup.pack%s", "");
        goto out;
    }
    for (int i = 0; i < as.count; i++) {
        Byml b;
        if (!byml_read(as.files[i].data, as.files[i].size, &b)) { fail(why, nwhy, "%s can't be read", as.files[i].name); goto out; }
        BymlNode *list = byml_hash_get(&b.root, "file_list"), *head = list ? byml_arr_at(list, 0) : NULL, *flags = list ? byml_arr_at(list, 1) : NULL;
        BymlNode *file = head ? byml_hash_get(head, "file_name") : NULL;
        bool good = file && file->type == BYML_STRING && flags && flags->type == BYML_ARRAY;
        for (int k = 0; good && k < nfiles; k++) {
            if (strcmp(files[k].name, file->v.str)) continue;
            for (int j = 0; good && j < flags->v.arr.n; j++) {
                BymlNode *name = byml_hash_get(&flags->v.arr.items[j], "DataName");
                good = name && name->type == BYML_STRING && add(&files[k], name->v.str);
            }
        }
        byml_free(&b);
        if (!good) { fail(why, nwhy, "%s isn't a save format", as.files[i].name); goto out; }
    }
    for (int k = 0; k < nfiles; k++) {
        if (!files[k].n) { fail(why, nwhy, "no format for %s", files[k].name); goto out; }
        qsort(files[k].flag, files[k].n, sizeof(Flag), by_crc);
    }
    for (int i = 0; i < ag.count; i++) {
        Byml b;
        if (!byml_read(ag.files[i].data, ag.files[i].size, &b)) { fail(why, nwhy, "%s can't be read", ag.files[i].name); goto out; }
        bool good = take_values(files, nfiles, &b.root);
        byml_free(&b);
        if (!good) { fail(why, nwhy, "out of memory%s", ""); goto out; }
    }
    for (int k = 0; k < nfiles; k++) {
        for (uint32_t i = 0; i < files[k].n; i++) {
            Flag *f = &files[k].flag[i];
            if (!f->count || (i && f[-1].crc == f->crc)) { fail(why, nwhy, "a flag of %s has no definition, or two", files[k].name); goto out; }
            f->first = files[k].npair;
            files[k].npair += f->count;
        }
        if (files[k].npair > PAIRS_MAX) { fail(why, nwhy, "%s is too large", files[k].name); goto out; }
    }
    ok = true;
out:
    sarc_free(&ab), sarc_free(&ag), sarc_free(&as);
    free(boot), free(gd), free(sv);
    return ok;
}

// ------------------------------------------------------------------ the list
static bool set_value(File *f, const char *name, uint32_t at, const char *val) {
    Flag *g = f ? find(f, botw_name_hash(name)) : NULL;
    if (!g || at >= g->count / WORDS[g->type]) return false;
    uint32_t *v = g->v + at * WORDS[g->type];
    size_t n = strlen(val);
    char *end;
    if (g->type >= T_STR32 && g->type <= T_STR256) {
        if (n < 2 || val[0] != '"' || val[n - 1] != '"' || n - 2 > WORDS[g->type] * 4 - 1) return false;
        memset(v, 0, WORDS[g->type] * 4);
        memcpy(v, val + 1, n - 2);
        return true;
    }
    if (g->type == T_BOOL || g->type == T_S32) {
        long x = strtol(val, &end, 10);
        if (end == val || *end || (g->type == T_BOOL && x != 0 && x != 1)) return false;
        *v = (uint32_t)x;
        return true;
    }
    for (uint32_t i = 0; i < WORDS[g->type]; i++) {  // (a vector: its numbers with spaces between)
        float x = strtof(val, &end);
        if (end == val) return false;
        memcpy(v + i, &x, 4);
        val = end;
    }
    return !*val;
}

static bool take_list(const char *list, File *files, int nfiles, char *why, size_t nwhy) {
    File *f = NULL;
    char line[256];
    for (const char *p = list; *p;) {
        size_t n = strcspn(p, "\n");
        const char *next = p[n] ? p + n + 1 : p + n;
        if (n >= sizeof line) return fail(why, nwhy, "the save's list has a line too long%s", "");
        memcpy(line, p, n), line[n] = 0;
        p = next;
        line[strcspn(line, "#\r")] = 0;
        for (size_t e = strlen(line); e && line[e - 1] == ' '; e--) line[e - 1] = 0;
        char name[128], val[128];
        unsigned at = 0;
        if (!line[strspn(line, " ")]) continue;
        if (sscanf(line, " [%127[^]]]", name) == 1) {
            f = NULL;
            for (int k = 0; k < nfiles; k++) if (!strcmp(files[k].name, name)) f = &files[k];
            if (!f) return fail(why, nwhy, "the save's list names an unknown file: %s", name);
        } else if ((sscanf(line, " %127[^][ =][%u] = %127[^\n]", name, &at, val) != 3 && (at = 0, sscanf(line, " %127[^][ =] = %127[^\n]", name, val) != 2)) ||
                   !set_value(f, name, at, val))
            return fail(why, nwhy, "the save's list: this game doesn't take \"%s\"", line);
    }
    return true;
}

// ------------------------------------------------------------------ the files
static bool write_file(const char *dir, const File *f) {
    char path[1300];
    if ((size_t)snprintf(path, sizeof path, "%s/%s", dir, f->name) >= sizeof path) return false;
    size_t n = 16 + 8 * (size_t)f->npair;
    uint32_t *d = malloc(n), *p = d;
    if (!d) return false;
    *p++ = BENCH_SAVE_VERSION, *p++ = 0xffffffffu, *p++ = 1;
    for (uint32_t i = 0; i < f->n; i++)
        for (uint32_t k = 0; k < f->flag[i].count; k++) *p++ = f->flag[i].crc, *p++ = f->flag[i].v[k];
    *p = 0xffffffffu;
    FILE *o = fopen(path, "wb");
    bool ok = o && fwrite(d, 1, n, o) == n;
    if (o) ok = !fclose(o) && ok;
    free(d);
    return ok;
}

bool bench_save_make(const char *list, BenchRomRead read, void *ud, const char *dir, uint64_t now, char *why, size_t nwhy) {
    File files[3] = {{.name = "game_data.sav"}, {.name = "caption.sav"}, {.name = "option.sav"}};
    char root[1100], slot[1200], t[24];
    bool ok = read_format(read, ud, files, 3, why, nwhy) && take_list(list, files, 3, why, nwhy);
    // (the slot's time: the game continues from the latest one)
    snprintf(t, sizeof t, "%d", (int)(uint32_t)now);
    if (ok && !(set_value(&files[1], "LastSaveTime_Lower", 0, t) && (snprintf(t, sizeof t, "%d", (int)(uint32_t)(now >> 32)), set_value(&files[1], "LastSaveTime_Upper", 0, t))))
        ok = fail(why, nwhy, "the slot takes no time%s", "");
    if (ok) {
        snprintf(root, sizeof root, "%s/save_0", dir);
        snprintf(slot, sizeof slot, "%s/0", root);
        mkdir(dir, 0755);
        if (mkdir(root, 0755) || mkdir(slot, 0755) || !write_file(slot, &files[0]) || !write_file(slot, &files[1]) || !write_file(root, &files[2]))
            ok = fail(why, nwhy, "can't write in %s", dir);
    }
    for (int k = 0; k < 3; k++) {
        for (uint32_t i = 0; i < files[k].n; i++) free(files[k].flag[i].v);
        free(files[k].flag);
    }
    return ok;
}
