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

// ---- the game's thread
void cheatvm_frame(void);                                   // one tick of every cheat that is on

// ---- parser and VM on their own (the host test, tools/test_cheatvm.c)
typedef struct CheatHost {
    uint64_t main_base;   // where "main" starts (0: no main region)
    uint64_t heap_base;   // where "heap" starts (0: none)
    uint64_t keys;        // the buttons held (Switch HID bit order)
    void *user;
    bool (*ok)(void *user, uint64_t addr, uint64_t size, bool write);  // [addr, addr+size) may be read / written
} CheatHost;
void cheatvm_unload(void);
int cheatvm_parse(const char *text, size_t len);            // entries kept (the master code included); replaces the old ones
bool cheatvm_has_master(void);
void cheatvm_tick(const CheatHost *h);                      // the master code, then each cheat that is on
// Registers after the last run of entry i (public index; -1: the master code): for the test
uint64_t cheatvm_reg(int i, int r);

#ifdef __cplusplus
}
#endif
