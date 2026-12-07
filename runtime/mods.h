// Game mods (Android; LASRecompAndroid's): folders in mods/ in the game's data folder (each game version its own),
// each with a romfs/ tree laid out as emulators take them
// (Eden, Ryujinx: <mod>/romfs/<the game's own paths>). Their files replace the game's when the game starts
// (services/fs.c) - a fan translation, retextures... Every mod found is on unless turned off in the menu's Mods page
// (ui/mods_tab.mm; botwrecompandroid.ini mods_off). Files the game doesn't have are added (services/fs.c
// add_new_files), new folders too.
#pragma once
#include <stdbool.h>
#include <stddef.h>

#define MODS_MAX 32
typedef struct {
    char name[96];  // its folder's name
    bool on;
    bool modules;   // it brings modules of its own: exefs/subsdk1-9 (code mods: runtime/codemods.h)
    bool code;      // ...and they're loaded: off unless the player turns them on (mods_code; #602)
    bool bnp;       // a BCML mod (.bnp) unpacked (runtime/bnp.h): merged with the game's files at the game's start
} ModInfo;

// The mods in mods/ in the player's order (the Mods page's Up/Down: botwrecompandroid.ini mods_order; mods with no place in
// it yet - new ones - come last, by name), up to max - a folder with romfs/ or exefs/ (code mods: runtime/codemods.h), or bnp/
// (a .bnp, runtime/bnp.h)
int mods_list(ModInfo *out, int max);
// A mod's folder (mods/<name>, or where its .link points)
bool mods_base(const char *name, char *out, size_t cap);
// Moves a mod up (delta -1) or down (+1) in that order; false at the end of the list. settings_save after. The top mod
// wins where two have the same file or the same exefs module, and its patches for main are applied over the lower ones'
bool mods_move(const char *name, int delta);
// Turns one on or off (botwrecompandroid.ini: settings_save after)
void mods_set(const char *name, bool on);
// Lets a mod's own modules (exefs/subsdkN) load, or not (botwrecompandroid.ini mods_code: settings_save after). Off by
// default: most of them are made for the Switch's game code (exlaunch hooks into it - BOTW Optimizer...), and loaded
// with the recompiled game they stop it after Play (#602, ended at "init subsdk3")
void mods_set_code(const char *name, bool on);
// An exefs file name that is an extra module: subsdk1 to subsdk9 (subsdk0 is the game's own)
bool mods_module_file(const char *file);
// The game opens its RomFS: the files of the mods that are on, looked up by mods_romfs_override from then on
void mods_scan(void);
// Host path of the file replacing RomFS file `path` ("regionUS/USen/message/System.msbt"): the first mod that's on (the top
// of the order) with that file. False: none.
bool mods_romfs_override(const char *path, char *out, size_t cap);
// The files of the mods that are on, after mods_scan: i from 0 to mods_file_count() - 1, sorted by RomFS path, each
// path once (the mod mods_romfs_override would take). False: past the end.
int mods_file_count(void);
bool mods_file(int i, const char **path, const char **host);
// Which image the lookups above are for: the game's (false, the default) or the DLC's - mod folders named for the
// DLC's title (01007EF00011F001), whose files are the DLC's own (services/fs.c)
void mods_select_dlc(bool dlc);
// The mod's own note - a .txt in its folder (Sobre.txt, README.txt...) - its first `cap` bytes, in the menu font's
// characters (ASCII and accented Latin letters; symbols and emoji left out). "" if it has none.
const char *mods_note(const char *name, char *buf, size_t cap);
// Files made for the Wii U (Cemu's mods: big-endian game files, Model/*.Tex1/Tex2.sbfres textures) are left out by
// mods_scan - served in place of the Switch's they close the game when it loads them. mods_wiiu_file: `rel` (its RomFS
// path) with its first n bytes `head` (Yaz0 undone) is one. mods_wiiu_files: how many the mod had at the last scan.
#include <stdint.h>
bool mods_wiiu_file(const char *rel, const uint8_t *head, size_t n);
int mods_wiiu_files(const char *name);
// BCML mods (.bnp, runtime/bnp.h): before mods_scan, the merged files of the ones that are on are built for the image
// being indexed (dlc: the DLC's; read: its files; game_id: names the game's files) into mods/.bnp-game or .bnp-dlc,
// which mods_scan serves before every mod. When that fails the .bnp mods are left out (their packs are partial: they
// crash the game as they are) and mods_bnp_error says why ("" when nothing failed at the last start).
#include "bnp.h"
void mods_bnp_prepare(bool dlc, BnpRead read, void *ud, const char *game_id);
const char *mods_bnp_error(void);
