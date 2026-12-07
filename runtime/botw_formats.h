// BOTW (Switch, little-endian) file formats in plain C11: Yaz0, SARC, AAMP v2, BYML v2/v3 and the RSTB resource size
// table. Written from the formats' public documentation and the game's own files (no oead code: that is GPL). Built
// for the co-op overlay (a new actor pack + ActorInfo + ResourceSizeTable entries made on the phone from the player's
// own game files), but it is generic.
//
// Conventions: every function that returns a buffer returns malloc'd memory (free with free() or the *_free
// function of its type); a malformed input makes a function return NULL / false, never crash (all reads are bounds
// checked and trees have a node budget). Pointers into a tree (list/object/param/entry) are valid until the
// container that holds them grows (an add may realloc): fetch them again after adding.
//
// The RSTB code is adapted from SavageWind-Coop runtime/services/fs.c (MIT).
#ifndef BOTW_FORMATS_H
#define BOTW_FORMATS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ------------------------------------------------------------------ CRC32 (the zlib one; names are hashed with it)
uint32_t botw_crc32(const void *data, size_t n);
static inline uint32_t botw_name_hash(const char *s) {  // AAMP / RSTB name hash: crc32 of the bytes
    size_t n = 0;
    while (s[n]) n++;
    return botw_crc32(s, n);
}

// ------------------------------------------------------------------ Yaz0
// Decompresses a Yaz0 file ("Yaz0", u32 BE size, 8 pad bytes, then the stream). NULL when it is not valid.
uint8_t *yaz0_decompress(const uint8_t *src, size_t n, size_t *out_n);
// Wraps data as Yaz0 WITHOUT compressing it (flag byte 0xFF + 8 literals per group: the same layout runtime/services/fs.c
// serves for a mod's uncompressed files; size 16 + n + ceil(n/8)). The game reads it like any Yaz0.
uint8_t *yaz0_store(const uint8_t *src, size_t n, size_t *out_n);
// Compresses data as Yaz0 (greedy LZ77, 4 KiB window): for files written to storage, about a third of yaz0_store's size.
uint8_t *yaz0_compress(const uint8_t *src, size_t n, size_t *out_n);

// ------------------------------------------------------------------ SARC
typedef struct {
    char *name;       // owned
    uint8_t *data;    // owned when `owned`, else points into the buffer the archive was read from
    size_t size;
    uint32_t align;   // writer: data alignment (power of two) or 0 for the default (sarc_default_align)
    bool owned;
} SarcFile;
typedef struct {
    SarcFile *files;
    int count, cap;
    uint32_t hash_mul;  // 0x65 for BOTW
} SarcArchive;

// Reads an archive (little-endian "SARC"). copy=false: the files point into d (keep d alive); true: they are copied.
bool sarc_read(const uint8_t *d, size_t n, bool copy, SarcArchive *out);
void sarc_free(SarcArchive *a);
void sarc_init(SarcArchive *a);                                  // an empty archive (hash_mul 0x65)
SarcFile *sarc_find(SarcArchive *a, const char *name);           // NULL when absent
// Adds a file (data copied), or replaces the one of that name. align 0 = default.
bool sarc_add(SarcArchive *a, const char *name, const uint8_t *data, size_t size, uint32_t align);
bool sarc_remove(SarcArchive *a, const char *name);
// Alignment the writer uses for a file without its own: 4 (what BOTW's own AAMP/BYML/Yaz0 members have), 0x1000 for
// BNTX/BNSH (GPU-mapped data).
uint32_t sarc_default_align(const uint8_t *data, size_t size);
// Writes the archive: nodes sorted by name hash, names in SFNT (4-byte aligned, flag 0x01000000), every file's data at
// its alignment, the data section aligned to the largest alignment used. Header: BOM 0xFEFF, version 0x0100.
uint8_t *sarc_write(const SarcArchive *a, size_t *out_n);

// ------------------------------------------------------------------ AAMP (parameter archive) version 2
typedef enum {
    AAMP_BOOL = 0, AAMP_F32, AAMP_INT, AAMP_VEC2, AAMP_VEC3, AAMP_VEC4, AAMP_COLOR, AAMP_STRING32, AAMP_STRING64,
    AAMP_CURVE1, AAMP_CURVE2, AAMP_CURVE3, AAMP_CURVE4, AAMP_BUFFER_INT, AAMP_BUFFER_F32, AAMP_STRING256, AAMP_QUAT,
    AAMP_U32, AAMP_BUFFER_U32, AAMP_BUFFER_BINARY, AAMP_STRING_REF
} AampType;

typedef struct {
    uint32_t name;    // crc32 of the name
    uint8_t type;     // AampType
    uint8_t *data;    // little-endian payload of non-string types (a buffer: its elements, `size` bytes); owned
    uint32_t size;    // bytes in data
    char *str;        // the string of String32/64/256/Ref params; owned
    uint32_t scratch; // (writer's)
} AampParam;
typedef struct { uint32_t name; AampParam *params; int n, cap; } AampObj;
typedef struct AampList {
    uint32_t name;
    struct AampList *lists; int nlists, cap_lists;
    AampObj *objs; int nobjs, cap_objs;
} AampList;
typedef struct {
    uint32_t version, flags, pio_version;
    uint8_t *pio_type; uint32_t pio_type_len;  // the "xml" string block after the header (kept as it was read)
    uint8_t *tail; uint32_t tail_len;          // bytes after the string section (the header's unknown section)
    AampList root;
} Aamp;

bool aamp_read(const uint8_t *d, size_t n, Aamp *out);
void aamp_free(Aamp *a);
// Writes the file the way the game's own tools lay it out: lists (children arrays in depth-first order), objects,
// parameters (children first), a data section with equal values shared, a string section with equal strings shared.
uint8_t *aamp_write(Aamp *a, size_t *out_n);
bool aamp_equal(const Aamp *a, const Aamp *b);          // same tree (names, order, types, values)

AampList *aamp_list_get(AampList *l, uint32_t name);    // child list; NULL when absent
AampObj *aamp_obj_get(AampList *l, uint32_t name);
AampParam *aamp_param_get(AampObj *o, uint32_t name);
// Setters keep the parameter's type. set_string: String32/64/256/Ref only; fixed ones need the string to fit (31/63/255).
bool aamp_param_set_string(AampParam *p, const char *s);
bool aamp_param_set_bool(AampParam *p, bool v);
bool aamp_param_set_int(AampParam *p, int32_t v);      // Int or U32
bool aamp_param_set_f32(AampParam *p, float v);
// Adding (pointers into the parent's arrays may move). A new object/list is empty. Names are crc32 hashes.
AampObj *aamp_list_add_obj(AampList *l, uint32_t name);
AampList *aamp_list_add_list(AampList *l, uint32_t name);
bool aamp_list_remove_obj(AampList *l, uint32_t name);
void aamp_list_clear_objs(AampList *l);
AampParam *aamp_obj_add_param(AampObj *o, uint32_t name, AampType type);   // zero / empty value
AampParam *aamp_obj_add_string(AampObj *o, uint32_t name, AampType type, const char *s);  // a string type
bool aamp_obj_remove_param(AampObj *o, uint32_t name);
// Deep copies into dst (an uninitialised / zeroed destination: its previous content is not freed).
bool aamp_obj_clone(AampObj *dst, const AampObj *src);
bool aamp_list_clone(AampList *dst, const AampList *src);
void aamp_list_free_contents(AampList *l);

// ------------------------------------------------------------------ BYML version 2/3 (little-endian "YB")
typedef enum {
    BYML_STRING = 0xA0, BYML_ARRAY = 0xC0, BYML_HASH = 0xC1, BYML_BOOL = 0xD0, BYML_INT = 0xD1, BYML_FLOAT = 0xD2,
    BYML_UINT = 0xD3, BYML_INT64 = 0xD4, BYML_UINT64 = 0xD5, BYML_DOUBLE = 0xD6, BYML_NULL = 0xFF
} BymlType;
typedef struct BymlNode BymlNode;
typedef struct BymlEntry BymlEntry;
struct BymlNode {
    uint8_t type;  // BymlType
    union {
        char *str;       // owned
        bool b;
        int32_t i;
        uint32_t u;
        float f;
        int64_t i64;
        uint64_t u64;
        double d;
        struct { BymlNode *items; int n, cap; } arr;
        struct { BymlEntry *items; int n, cap; } hash;
    } v;
};
struct BymlEntry { char *key; BymlNode val; };  // key owned
typedef struct { uint16_t version; BymlNode root; } Byml;

bool byml_read(const uint8_t *d, size_t n, Byml *out);
void byml_free(Byml *b);
// Writes the tree (the version it was read with): key and string tables sorted by byte order (no duplicates), hash
// entries by key index, identical containers shared, 64-bit values in 8-byte aligned slots. The root is written last.
uint8_t *byml_write(const Byml *b, size_t *out_n);
bool byml_equal(const BymlNode *a, const BymlNode *b);   // floats compare by bits
void byml_node_free(BymlNode *n);                        // frees what it owns, leaves a null node
bool byml_node_clone(BymlNode *dst, const BymlNode *src);

BymlNode *byml_hash_get(BymlNode *hash, const char *key);   // NULL when absent / not a hash
BymlNode *byml_arr_at(BymlNode *arr, int i);
// Set (add or replace) a key of a hash node. set_int keeps an existing UINT / INT type, else makes INT.
bool byml_hash_set_string(BymlNode *hash, const char *key, const char *s);
bool byml_hash_set_int(BymlNode *hash, const char *key, int64_t v);
bool byml_hash_set_float(BymlNode *hash, const char *key, float v);
bool byml_hash_set_bool(BymlNode *hash, const char *key, bool v);
bool byml_hash_remove(BymlNode *hash, const char *key);
// Sets key to *val (moved: *val is left a null node), replacing what it held.
bool byml_hash_put(BymlNode *hash, const char *key, BymlNode *val);
// Inserts `item` (moved: *item is cleared) into an array at index idx (idx == n appends).
bool byml_arr_insert(BymlNode *arr, int idx, BymlNode *item);
bool byml_arr_remove(BymlNode *arr, int idx);
void byml_node_set_uint(BymlNode *n, uint32_t v);        // turns n into a UINT node (frees what it held)

// ------------------------------------------------------------------ RSTB (ResourceSizeTable, after Yaz0)
typedef struct { uint32_t crc, size; } RstbCrcEntry;
typedef struct { char name[128]; uint32_t size; } RstbNameEntry;
typedef struct {
    RstbCrcEntry *crc; uint32_t ncrc, cap_crc;     // sorted by crc
    RstbNameEntry *names; uint32_t nname;
} Rstb;
bool rstb_read(const uint8_t *d, size_t n, Rstb *out);
void rstb_free(Rstb *t);
uint8_t *rstb_write(const Rstb *t, size_t *out_n);
// The table's name for a RomFS path: Yaz0 files drop the 's' their extension starts with (X.sbactorpack ->
// X.bactorpack; .sarc keeps it).
void rstb_name_from_path(const char *path, char *out, size_t cap);
bool rstb_get(const Rstb *t, const char *name, uint32_t *size);   // the name table first, then the crc table
// Sets the size of name: the name table entry if it has one, else the crc entry (a crc shared with another name is
// overwritten: use the name table for such names, adding to it is not supported), else a new crc entry in order.
bool rstb_set(Rstb *t, const char *name, uint32_t size);
// Takes name's entry out of the table (the game then sizes that file's resource itself). False: it had none.
bool rstb_remove(Rstb *t, const char *name);

#ifdef __cplusplus
}
#endif
#endif
