// BCML mods (.bnp, Switch) for the menu's Mods page. A .bnp is a 7z archive: the mod's files (01007EF00011E000/romfs,
// the DLC's in 01007EF00011F001/romfs) and logs/ of what BCML merges at install - its packs are PARTIAL (the files the
// same as the game's are taken out, nested packs too), ActorInfo, the ResourceSizeTable, game/save data flags, shops,
// texts and AAMP edits are diffs against the game. Played as they are they crash the game, so:
//   - bnp_unpack (import): the archive becomes a mod folder - romfs/, dlc/romfs/, bnp/info.json, bnp/logs/, about.txt
//     (its name and description) - without its own ResourceSizeTable. A Wii U .bnp is refused.
//   - bnp_merge (each start of the game, before the mods are scanned): from the player's own game files, the merged files
//     of every .bnp mod that's on go into one folder (mods/.bnp-game, .bnp-dlc: runtime/mods.c serves it before every mod):
//     the packs (the game's + each mod's, nested packs merged too), shop and AAMP edits (shop.aamp, deepmerge.aamp),
//     Bootup.pack's game data / save data flags, the texts (Bootup_<lang>.pack), ActorInfo and the ResourceSizeTable
//     (the game's, with rstb.json's sizes). Rebuilt only when the mods, the game or this code change (its stamp).
// The merge rules follow BCML's (the formats from its logs; no BCML code: it is GPL). Not merged yet: aslist.aamp,
// map units, events, quests, effects... - noted in the log (bnp_unsupported).
// Plain C11 + POSIX files (runtime/botw_formats.h, bnp_parse.h, msbt.h; the 7z reader: third_party/lzma).
#ifndef BNP_H
#define BNP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BNP_VERSION "1"  // (in the merged folders' stamp: a change rebuilds them)

// Reads one file of the game's image by its RomFS path; malloc'd bytes (*n) or NULL.
typedef uint8_t *(*BnpRead)(void *ud, const char *path, size_t *n);

// Where log lines go (runtime/mods.c: the app's log; NULL: nowhere)
extern void (*bnp_log)(const char *line);

// Import: unpacks the .bnp at bnp_path into mod_dir (created; it must not exist yet). False + why (English, for the menu)
// when it isn't a .bnp, is made for the Wii U, or can't be unpacked (what was unpacked is removed).
bool bnp_unpack(const char *bnp_path, const char *mod_dir, char *why, size_t why_size);

// mod_dir holds an unpacked .bnp (bnp/info.json)
bool bnp_is_mod(const char *mod_dir);

// Boot: merges the .bnp mods in mod_dirs (n of them, the first one's changes win, as the menu's mod order) into out_dir
// (romfs/ under it), from the game's image (dlc: the DLC's - only its packs). game_id names the game's files (a change
// rebuilds). Nothing to do when out_dir's stamp matches. n == 0 removes out_dir. False + why: out_dir has no usable
// merge (the caller then leaves those mods out: their partial packs crash the game).
bool bnp_merge(const char *const *mod_dirs, int n, bool dlc, BnpRead read, void *ud, const char *game_id,
               const char *out_dir, char *why, size_t why_size);

// What the mod at mod_dir needs that bnp_merge doesn't do (its logs' names, ", "-separated; "" when none)
const char *bnp_unsupported(const char *mod_dir, char *buf, size_t cap);

#ifdef __cplusplus
}
#endif
#endif
