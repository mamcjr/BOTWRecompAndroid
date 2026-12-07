// Text readers for the logs a BCML mod (.bnp) carries (runtime/bnp.c): JSON (rstb.json, packs.json, texts.json) and
// the YAML that oead writes for BYML trees (actorinfo.yml, gamedata.yml, savedata.yml). Both read into BymlNode trees
// (runtime/botw_formats.h), keys in the order they were written. Plain C11; a malformed text returns false.
//
// YAML: the subset oead's byml.to_text writes - block mappings and sequences (a sequence may sit at its key's own
// indent), flow {..} / [..] (which may span lines), plain / '..' / ".." scalars, the tags !u (u32), !l (s64),
// !ul (u64), !f64 (double). Plain scalars: true/false, null/~, integers (0x.. too) -> INT (INT64 past 32 bits),
// numbers with '.', 'e', .inf or .nan -> FLOAT, anything else (an empty value included) -> STRING.
#ifndef BNP_PARSE_H
#define BNP_PARSE_H

#include "botw_formats.h"

#ifdef __cplusplus
extern "C" {
#endif

// JSON: objects -> HASH, arrays -> ARRAY, strings -> STRING (UTF-8), integers -> INT (INT64 when wider), other numbers
// -> DOUBLE, true/false -> BOOL, null -> NULL.
bool bnp_json_parse(const char *s, size_t n, BymlNode *out);
bool bnp_yaml_parse(const char *s, size_t n, BymlNode *out);

#ifdef __cplusplus
}
#endif
#endif
