// Moving a cheat file to another version of the game (cheat files are for one build: addresses are "main + offset",
// and every version of the game has its own main). Where a cheat file exists for another version whose main we have
// (or whose signatures we recorded), each main offset a cheat uses is looked for in the running version's main by the
// code around it, and a cheat is moved only where every address it uses was found, one place, by code that is the
// same. The method, for an offset X of the old main:
//   - X inside the code: the 16 instructions at X, with the fields that move with the code left out (branch targets,
//     page addresses, the low part of an address added to a page) - found again in the new code, once.
//   - X anywhere else (read-only data, data, bss): the places in the old code that compute X (ADRP, then ADD or
//     LDR/STR with the offset: how the compiler addresses a global) are each a 16-instruction window; the windows that
//     are found once in the old code and once in the new code give the new address of X where they compute it. The
//     addresses windows agree on (all of them, and at least two when it had two) are the answer; windows that
//     disagree, or none that is found once, leave it unmoved, with the reason.
// Nothing about the heap can be moved: heap addresses depend on what the game allocates, not on its code. No Android
// or runtime types here: tools/test_cheatreloc.c runs it on synthetic images.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RELOC_WIN 16     // instructions in a window
#define RELOC_SITES 8    // windows kept for one offset
#define RELOC_PRE 6      // a window starts this many instructions before its ADRP
#define RELOC_WHY 80

// A main module's image as the game maps it (text, read-only data, data; offsets from the image's start)
typedef struct {
    uint8_t *p;           // the file-backed bytes (text, rodata, data)
    uint64_t len;         // their length
    uint64_t text_size;   // code: [0, text_size)
    uint64_t size;        // with bss: offsets below this are inside the module
    uint8_t build_id[32]; // the NSO's module id
} RelocImage;

// Reads and decompresses an NSO. false: not one, or too large.
bool reloc_nso_load(const char *path, RelocImage *im);
void reloc_free(RelocImage *im);

typedef struct { uint8_t d; uint32_t w[RELOC_WIN]; } RelocSite;   // d: instructions from the ADRP to its use (0: code window)

// What is known of one main offset of the old version, enough to find it in another
typedef struct {
    uint64_t off;
    int kind;                    // 0: none (why says), 1: a code window, 2: places that compute it
    int nsites;
    RelocSite site[RELOC_SITES];
    char why[RELOC_WHY];
} RelocSig;

// Fills sigs[i] (its off set) from the old image. One pass over the code, one more to keep the windows that are unique there.
void reloc_signatures(const RelocImage *old, RelocSig *sigs, int n);

typedef struct { uint64_t from, to; bool ok; char why[RELOC_WHY]; } RelocMove;
// moves[i].from = sigs[i].off: where it is in the new image, or why it is not found
void reloc_resolve(const RelocImage *nw, const RelocSig *sigs, RelocMove *moves, int n);

// Records on disk (text): the signatures of one cheat file, with a hash of the file they were made for
uint64_t reloc_hash(const void *p, size_t n);
bool reloc_sigs_write(const char *path, uint64_t file_hash, const RelocSig *sigs, int n);
// Returns the signatures (malloc: free), n of them; NULL when the file isn't there, is for another cheat file or is damaged
RelocSig *reloc_sigs_read(const char *path, uint64_t file_hash, int *n);
bool reloc_moves_write(const char *path, uint64_t file_hash, const RelocMove *m, int n);
RelocMove *reloc_moves_read(const char *path, uint64_t file_hash, int *n);
