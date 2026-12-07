// MSBT (the game's message files, "MsgStdBn", little-endian, UTF-16): read, add or replace a text by its label, write.
// Written from the format's public documentation, for the .bnp text merge (runtime/bnp.c). LBL1, ATR1 and TXT2 are
// rebuilt on write; other sections are kept as they were (TSY1, one u32 per text, gets entries for new texts).
#ifndef MSBT_H
#define MSBT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { char *label; uint32_t index; } MsbtLabel;
typedef struct { uint16_t *u; size_t n; } MsbtText;  // UTF-16 code units, the terminating 0 included
typedef struct { char magic[4]; uint8_t *body; size_t n; } MsbtSection;
typedef struct {
    uint8_t header[0x20];
    uint32_t slots;                // LBL1's hash slots (101 in BOTW)
    MsbtLabel *labels; int nlabels, cap_labels;
    MsbtText *texts; int ntexts, cap_texts;
    uint32_t atr_size;             // ATR1: bytes per text (0 in BOTW's)
    uint8_t *atr; size_t atr_n;    // ATR1 entries (ntexts * atr_size)
    uint8_t *atr_tail; size_t atr_tail_n;  // what follows them (attribute strings)
    MsbtSection *secs; int nsecs;  // every section in order (LBL1/ATR1/TXT2/TSY1 bodies unused: rebuilt)
} Msbt;

bool msbt_read(const uint8_t *d, size_t n, Msbt *out);
void msbt_free(Msbt *m);
// Sets label's text (UTF-16 units, without a terminator: one is added); a label it doesn't have is added at the end.
bool msbt_set(Msbt *m, const char *label, const uint16_t *u, size_t n);
// The text of a label (its units with the terminator), NULL when absent
const MsbtText *msbt_get(const Msbt *m, const char *label);
uint8_t *msbt_write(const Msbt *m, size_t *out_n);

#ifdef __cplusplus
}
#endif
#endif
