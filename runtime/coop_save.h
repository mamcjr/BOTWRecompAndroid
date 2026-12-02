// Co-op saves, "the world is the host's" (C11, POSIX files, libc + botw_formats): a guest joins the host's world with the
// own Link. join = the host's game_data.sav with the PLAYER groups of the guest's; leave = the guest's original with the
// PLAYER groups of the session's. Game 1.9.0 only (save header 0x4730, which 1.8.2 has too).
//
// game_data.sav: u32 version, u32 0xffffffff, u32 1, then pairs {u32 crc32(flag name), u32 value} sorted by crc (unsigned),
// an array or a string repeating its crc for each word, then u32 0xffffffff. No checksum. Every save of a version has the
// same groups in the same order (checked: the table knows every group and its length). caption.sav and option.sav: alike.
//
// The flags' names, types and limits come from the player's own game (Bootup.pack, GameData), read once and kept in a
// cache file; the classes are name patterns in coop_save.c.
#ifndef COOP_SAVE_H
#define COOP_SAVE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "coop_overlay.h"  // CoopRomRead

#ifdef __cplusplus
extern "C" {
#endif

#define COOP_SAVE_VERSION 0x4730u
#define COOP_SAVE_MAX (4u << 20)     // a game_data.sav larger than this isn't one
#define COOP_SAVE_LOANS 16

typedef enum {         // session save takes it from ...        the guest's save after leaving has ...
    COOP_CLS_WORLD,    // the host                              the guest's original
    COOP_CLS_SESSION,  // the host (positions, time, weather)   the guest's original
    COOP_CLS_PLAYER,   // the guest                             the session's
    COOP_CLS_LOCAL,    // the guest                             the guest's original (album, Hero's Path, sword trials)
    COOP_CLS_LOAN,     // the guest or the host (bools)         the original when it was the host's, else the session's
    COOP_CLS_PICT,     // the guest (compendium picture sizes)  the original when it has one, else the session's
    COOP_CLS_RESET,    // 0                                     the guest's original
    COOP_CLS_COUNT
} CoopSaveClass;
typedef enum { COOP_T_BOOL, COOP_T_S32, COOP_T_F32, COOP_T_STR32, COOP_T_STR64, COOP_T_STR256, COOP_T_VEC2, COOP_T_VEC3, COOP_T_VEC4 } CoopSaveType;

typedef struct {
    uint32_t crc, first, count;  // pairs [first, first + count) of the file
    uint32_t min, max;           // raw s32 / f32 bits
    uint8_t cls, type, pad[2];
} CoopSaveFlag;
typedef struct { CoopSaveFlag *flag; uint32_t nflag, npair; } CoopSaveFormat;  // sorted by crc
typedef struct { CoopSaveFormat game, caption; } CoopSaveTable;

// ------------------------------------------------------------------ the table
// Reads Pack/Bootup.pack through `read`. names (may be NULL) gets every flag (tests, reports).
bool coop_save_table_build(CoopRomRead read, void *ud, CoopSaveTable *t,
                           void (*names)(void *ud, bool caption, const char *name, CoopSaveClass cls), void *names_ud,
                           char *why, size_t why_size);
bool coop_save_table_load(const char *path, CoopSaveTable *t);                 // false: absent, another version, damaged
bool coop_save_table_store(const char *path, const CoopSaveTable *t);          // (atomic)
// load, else build + store. The cache: next to the overlay (it is derived from game data: never in the repo).
bool coop_save_table_get(const char *cache, CoopRomRead read, void *ud, CoopSaveTable *t, char *why, size_t why_size);
void coop_save_table_free(CoopSaveTable *t);
CoopSaveClass coop_save_classify(const char *name);
const CoopSaveFlag *coop_save_flag(const CoopSaveFormat *f, const char *name);  // NULL when absent

// ------------------------------------------------------------------ save files in memory
// Header, exact size, every group in its place, the terminator.
bool coop_save_check(const CoopSaveFormat *f, const uint8_t *d, size_t n, char *why, size_t why_size);

typedef struct {
    uint32_t sanitized;              // the host's values out of the flag's type or limits: the guest's taken instead
    uint32_t loan[COOP_SAVE_LOANS];  // crcs of the LOAN flags the host lent (the guest hadn't them)
    int nloan;
    uint32_t loan_items;             // bits: 1 the paraglider, 2 the Sheikah Slate (lent pouch items)
    int world_items, kept_items;     // join: the host's quest items put in; leave: the guest's quest items put back
    int dropped_items;               // leave: items that stay with the host's world (quest items, the Master Sword)
    bool host_hard;                  // the host's save is a Master Mode one (the session dir functions)
    int slot;                        // the slot written (session: in the session dir; leave: in the guest's save), -1 none
    bool written;                    // leave: false when nothing the Link has changed (no slot needed)
    char backup[1300];               // leave: where the slot it replaced went ("" when it took a free one)
} CoopSaveInfo;

// Both return malloc'd bytes of the same size as the inputs (NULL and a reason in why). info may be NULL.
uint8_t *coop_save_join(const CoopSaveTable *t, const uint8_t *host, size_t nhost, const uint8_t *guest, size_t nguest,
                        size_t *out_n, CoopSaveInfo *info, char *why, size_t why_size);
// loans: the join's info (NULL: nothing was lent).
uint8_t *coop_save_leave(const CoopSaveTable *t, const uint8_t *original, size_t norig, const uint8_t *session,
                         size_t nsession, const CoopSaveInfo *loans, size_t *out_n, CoopSaveInfo *info, char *why, size_t why_size);

// ------------------------------------------------------------------ save folders
// A "root" is the folder the game mounts (<LARECOMP_SAVE_DIR>/save_0): slots 0-5 (normal) and 6-7 (Master Mode), each with
// game_data.sav, caption.sav, caption.jpg; option.sav; tracker/, album/, pict_book/.
// A slot is offered by Load / Continue when its caption.sav says so (no IsLogicalDelete; Continue: the latest
// LastSaveTime of the mode option.sav's IsLastPlayHardMode names); the tracker files are only the Hero's Path.
// The newest usable slot (hard: -1 any, 0 normal, 1 Master Mode); -1 when none.
int coop_save_newest_slot(const CoopSaveTable *t, const char *root, int hard);

// (no caption.jpg: a picture from the network has no business in the game's decoder; the slot shows the guest's own)
typedef struct { const uint8_t *game, *caption; size_t ngame, ncaption; } CoopSaveHost;

// Makes session_dir (a folder for LARECOMP_SAVE_DIR) with save_0 and one slot: the host's world, the guest's Link.
// guest_slot -1: the newest. An unfinished session there is kept beside it as <session_dir>.before[-n]. now: unix time.
bool coop_save_session_prepare(const CoopSaveTable *t, const char *guest_root, int guest_slot, const CoopSaveHost *host,
                               const char *session_dir, uint64_t now, CoopSaveInfo *info, char *why, size_t why_size);
bool coop_save_session_pending(const char *session_dir);  // a session nobody has left yet (the app was killed in it)
// Merges the session's newest usable slot into a free slot of the guest's save, or over the oldest autosave (which goes
// to <guest_root>.before-coop[-n]/<slot> first); then session_dir becomes <session_dir>.done. Call with the game's save
// closed (after the game's last Commit, before the reboot that mounts the guest's own save again).
bool coop_save_session_leave(const CoopSaveTable *t, const char *guest_root, const char *session_dir, uint64_t now,
                             CoopSaveInfo *info, char *why, size_t why_size);

#ifdef __cplusplus
}
#endif
#endif
