// Cheat files (Atmosphere's format: a .txt of "[Name]" entries, each a list of 32-bit hex words, the codes of a small
// virtual machine). The Cheats page lists the file's entries as toggles; the VM runs them on the game's thread, once
// per game frame (runtime/coop.c's rt_coop_frame), as plain reads and writes of the game's memory. Which file: the one
// named after the running game's main executable build id (its first 8 bytes, 16 hex digits) in <data root>/cheats/ -
// so every game version has its own, and a file made for another build is never run. Off at every start, not saved.
//
// Memory: "main" is the game's main module, "heap" the guest heap, "non-relative" an address as the game's own pointers
// hold it (this port's host addresses). Alias and ASLR have no meaning here: a cheat that uses them is unusable (not
// run, the page says why). Every access is checked against the guest's mapped memory first (the module image, the
// heap, mapped memory; writes: not the module's code); one outside stops that cheat for the frame and is logged once.
//
// Cheats that change the game's code (#846: "04000000 00CC7430 D503201F", an instruction of main) run in Native mode only:
// there the game's own instructions run (runtime/native.c), in Recompiled mode the library built from them does. Their
// words are gathered while the cheats run and put into the code together at the end of the tick, only where they differ
// from what is there; the game's instruction comes back when the entry that changed it is turned off, when the file is read
// again and in a co-op room. A key held only once is enough, as on the Switch: a change stays until the entry is off.
// Of two entries that change the same instruction the last to write it wins, until it is turned off.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CHEATVM_MAX 256         // entries in a file (the master code included)
#define CHEATVM_WORDS 0x400     // 32-bit words in one entry
#define CHEATVM_NAME 64

#ifdef __cplusplus
extern "C" {
#endif

// ---- for the menu (any thread)
bool cheatvm_loaded(void);                                  // a file was found for this build (even with nothing usable)
int cheatvm_count(void);                                    // toggles: the entries but the master code
const char *cheatvm_name(int i);                            // the name between the brackets, as written
bool cheatvm_on(int i);
void cheatvm_set(int i, bool on);                           // an unusable one stays off
bool cheatvm_usable(int i, const char **why);               // false: why says (a static or file-lifetime string)
bool cheatvm_any_on(void);                                  // the VM has something to run (a toggle, or the master code)
const char *cheatvm_folder(void);                           // where the file goes: <data root>/cheats
const char *cheatvm_build_id(void);                         // the file's name without ".txt": 16 lower-case hex digits
const char *cheatvm_file(void);                             // the file that was loaded ("" if none)
// Which build a cheat file is for, by its name (Atmosphere's are the build id: 16 hex digits, or all 32 / 64 of it): -1
// this one's, or the name doesn't say; else another's - the game version (160...), 0 when it is none we know
int cheatvm_other_version(const char *file_name);
// A file made for another version of the game, moved to this one (runtime/cheatreloc.h): which version ("1.6.0"; "" when
// the file is this build's own), and how each entry fared: 0 as written, 1 moved (its main addresses found by the code
// around them), 2 moved, and it also reaches things through pointers - the offsets inside those objects aren't checked
const char *cheatvm_moved_from(void);
int cheatvm_moved(int i);
void cheatvm_reload(void);                                  // the file read again (it was replaced): every toggle off; the menu's thread (#735)

// ---- moving a file to another version (runtime/cheatreloc.c; the host test, tools/test_cheatreloc.c)
// The distinct main offsets the entries address by a fixed number (main + offset), ascending: up to max, the count
int cheatvm_main_offsets(uint64_t *out, int max);
typedef struct { uint64_t from, to; bool ok; const char *why; } CheatMove;
// Rewrites each entry's fixed main addresses by `moves` (ascending by from). An entry stays usable only when every one
// was moved; it is unusable, with the reason, when one wasn't, when it names a fixed heap or absolute address (those
// can't be matched between versions), or when nothing in it can be checked against the new version.
void cheatvm_relocate(const CheatMove *moves, int n);

// ---- the game's thread
void cheatvm_frame(void);                                   // one tick of every cheat that is on
void cheatvm_pause(void);                                   // a frame without them (a co-op room): the game's own code back

// ---- parser and VM on their own (the host test, tools/test_cheatvm.c)
typedef struct CheatWord { uint64_t addr; uint32_t word; } CheatWord;
typedef struct CheatHost {
    uint64_t main_base;   // where "main" starts (0: no main region)
    uint64_t heap_base;   // where "heap" starts (0: none)
    uint64_t keys;        // the buttons held (Switch HID bit order)
    void *user;
    bool (*ok)(void *user, uint64_t addr, uint64_t size, bool write);  // [addr, addr+size) may be read / written
    // The game's code cheats may change, [code_lo, code_hi) (0, 0: none), and what puts n words there at once, in order
    // (false: it couldn't, nothing changed)
    uint64_t code_lo, code_hi;
    bool (*code_write)(void *user, const CheatWord *w, int n);
} CheatHost;
void cheatvm_unload(void);
bool cheatvm_name_build(const char *file_name, char out[17]);  // the build id a file is named after, 16 lower-case digits
int cheatvm_parse(const char *text, size_t len);            // entries kept (the master code included); replaces the old ones
bool cheatvm_has_master(void);
void cheatvm_tick(const CheatHost *h);                      // the master code, then each cheat that is on
void cheatvm_code_restore(const CheatHost *h);              // the game's own instructions back until the next tick
int cheatvm_code_words(void);                               // instructions changed now
void cheatvm_code_forget(void);                             // the code was loaded anew: nothing in it is changed
// Which entries change main's code, [0, text) of it, by a fixed address; one that can't work there (it jumps out of the
// code, or holds an instruction that only fits the version it was moved from) becomes unusable
void cheatvm_mark_code(uint64_t text);
// Registers after the last run of entry i (public index; -1: the master code): for the test
uint64_t cheatvm_reg(int i, int r);

#ifdef __cplusplus
}
#endif
