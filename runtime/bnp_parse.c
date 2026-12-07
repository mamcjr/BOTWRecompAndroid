// JSON and oead-YAML readers for a .bnp's logs: see bnp_parse.h.
#include "bnp_parse.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DEPTH 64

// ------------------------------------------------------------------ nodes
static void node_null(BymlNode *n) { memset(n, 0, sizeof *n), n->type = BYML_NULL; }
static void node_array(BymlNode *n) { memset(n, 0, sizeof *n), n->type = BYML_ARRAY; }
static void node_hash(BymlNode *n) { memset(n, 0, sizeof *n), n->type = BYML_HASH; }
static bool node_string(BymlNode *n, const char *s, size_t len) {
    memset(n, 0, sizeof *n);
    n->type = BYML_STRING;
    n->v.str = malloc(len + 1);
    if (!n->v.str) return n->type = BYML_NULL, false;
    memcpy(n->v.str, s, len);
    n->v.str[len] = 0;
    return true;
}
static bool arr_push(BymlNode *arr, BymlNode *item) {
    if (byml_arr_insert(arr, arr->v.arr.n, item)) return true;
    byml_node_free(item);
    return false;
}

// a growing string
typedef struct { char *p; size_t n, cap; } Str;
static bool str_put(Str *s, const char *d, size_t n) {
    if (s->n + n + 1 > s->cap) {
        size_t c = s->cap ? s->cap : 32;
        while (c < s->n + n + 1) c *= 2;
        char *p = realloc(s->p, c);
        if (!p) return false;
        s->p = p, s->cap = c;
    }
    memcpy(s->p + s->n, d, n);
    s->n += n;
    s->p[s->n] = 0;
    return true;
}
static bool str_utf8(Str *s, uint32_t cp) {
    char b[4];
    size_t n;
    if (cp < 0x80) b[0] = (char)cp, n = 1;
    else if (cp < 0x800) b[0] = (char)(0xC0 | cp >> 6), b[1] = (char)(0x80 | (cp & 0x3F)), n = 2;
    else if (cp < 0x10000) b[0] = (char)(0xE0 | cp >> 12), b[1] = (char)(0x80 | (cp >> 6 & 0x3F)), b[2] = (char)(0x80 | (cp & 0x3F)), n = 3;
    else b[0] = (char)(0xF0 | cp >> 18), b[1] = (char)(0x80 | (cp >> 12 & 0x3F)), b[2] = (char)(0x80 | (cp >> 6 & 0x3F)),
         b[3] = (char)(0x80 | (cp & 0x3F)), n = 4;
    return str_put(s, b, n);
}
static int hexval(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

typedef struct { const char *s; size_t n, i; int depth; } P;
static int peek(P *p) { return p->i < p->n ? (unsigned char)p->s[p->i] : -1; }

// \uXXXX (and a following low surrogate) at p->i (just past the 'u')
static bool read_u(P *p, Str *out) {
    uint32_t cp = 0;
    for (int k = 0; k < 4; k++) {
        int h = p->i < p->n ? hexval(p->s[p->i]) : -1;
        if (h < 0) return false;
        cp = cp << 4 | (uint32_t)h, p->i++;
    }
    if (cp >= 0xD800 && cp < 0xDC00 && p->i + 6 <= p->n && p->s[p->i] == '\\' && p->s[p->i + 1] == 'u') {
        uint32_t lo = 0;
        for (int k = 0; k < 4; k++) {
            int h = hexval(p->s[p->i + 2 + k]);
            if (h < 0) return false;
            lo = lo << 4 | (uint32_t)h;
        }
        if (lo >= 0xDC00 && lo < 0xE000) cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00), p->i += 6;
    }
    return str_utf8(out, cp);
}

// ------------------------------------------------------------------ JSON
static void json_ws(P *p) {
    while (p->i < p->n && (p->s[p->i] == ' ' || p->s[p->i] == '\t' || p->s[p->i] == '\n' || p->s[p->i] == '\r')) p->i++;
}

static bool json_string(P *p, Str *out) {
    if (peek(p) != '"') return false;
    p->i++;
    while (p->i < p->n) {
        char c = p->s[p->i++];
        if (c == '"') return str_put(out, "", 0);
        if (c != '\\') {
            if (!str_put(out, &c, 1)) return false;
            continue;
        }
        if (p->i >= p->n) return false;
        char e = p->s[p->i++], r;
        switch (e) {
        case 'n': r = '\n'; break;
        case 't': r = '\t'; break;
        case 'r': r = '\r'; break;
        case 'b': r = '\b'; break;
        case 'f': r = '\f'; break;
        case 'u': if (!read_u(p, out)) return false; continue;
        default: r = e; break;  // \" \\ \/
        }
        if (!str_put(out, &r, 1)) return false;
    }
    return false;
}

static bool number_node(const char *t, size_t len, BymlNode *out, bool allow_hex) {
    char buf[64];
    if (!len || len >= sizeof buf) return false;
    memcpy(buf, t, len);
    buf[len] = 0;
    char *end;
    const char *d = buf + (buf[0] == '-' || buf[0] == '+');
    bool hex = allow_hex && d[0] == '0' && (d[1] == 'x' || d[1] == 'X');
    bool isint = hex ? d[2] != 0 : *d != 0;
    for (const char *c = hex ? d + 2 : d; *c && isint; c++) isint = hex ? hexval(*c) >= 0 : (*c >= '0' && *c <= '9');
    memset(out, 0, sizeof *out);
    if (isint) {
        errno = 0;
        long long v = strtoll(buf, &end, hex ? 16 : 10);
        if (errno || *end) {  // (past s64: a u64)
            errno = 0;
            unsigned long long u = strtoull(buf, &end, hex ? 16 : 10);
            if (errno || *end || buf[0] == '-') return false;
            out->type = BYML_UINT64, out->v.u64 = u;
            return true;
        }
        if (v >= INT32_MIN && v <= INT32_MAX) out->type = BYML_INT, out->v.i = (int32_t)v;
        else out->type = BYML_INT64, out->v.i64 = v;
        return true;
    }
    // a float: digits, at most one '.', an optional exponent (strtod's other forms - hex floats, inf - are not numbers here)
    bool digit = false;
    const char *c = d;
    while (*c >= '0' && *c <= '9') c++, digit = true;
    if (*c == '.') for (c++; *c >= '0' && *c <= '9'; c++) digit = true;
    if (!digit) return false;
    if (*c == 'e' || *c == 'E') {
        c++;
        if (*c == '+' || *c == '-') c++;
        if (!(*c >= '0' && *c <= '9')) return false;
        while (*c >= '0' && *c <= '9') c++;
    }
    if (*c) return false;
    out->type = BYML_DOUBLE, out->v.d = strtod(buf, &end);
    return true;
}

static bool json_value(P *p, BymlNode *out) {
    json_ws(p);
    node_null(out);
    if (++p->depth > MAX_DEPTH) return false;
    bool ok = false;
    int c = peek(p);
    if (c == '{') {
        p->i++;
        node_hash(out);
        json_ws(p);
        if (peek(p) == '}') { p->i++; ok = true; goto done; }
        for (;;) {
            json_ws(p);
            Str k = {0};
            if (!json_string(p, &k)) { free(k.p); goto done; }
            json_ws(p);
            if (peek(p) != ':') { free(k.p); goto done; }
            p->i++;
            BymlNode v;
            if (!json_value(p, &v)) { free(k.p), byml_node_free(&v); goto done; }
            bool put = byml_hash_put(out, k.p, &v);
            free(k.p), byml_node_free(&v);
            if (!put) goto done;
            json_ws(p);
            if (peek(p) == ',') { p->i++; continue; }
            if (peek(p) == '}') { p->i++; ok = true; }
            goto done;
        }
    } else if (c == '[') {
        p->i++;
        node_array(out);
        json_ws(p);
        if (peek(p) == ']') { p->i++; ok = true; goto done; }
        for (;;) {
            BymlNode v;
            if (!json_value(p, &v)) { byml_node_free(&v); goto done; }
            if (!arr_push(out, &v)) goto done;
            json_ws(p);
            if (peek(p) == ',') { p->i++; continue; }
            if (peek(p) == ']') { p->i++; ok = true; }
            goto done;
        }
    } else if (c == '"') {
        Str s = {0};
        if (json_string(p, &s)) ok = node_string(out, s.p ? s.p : "", s.n);
        free(s.p);
    } else if (c == 't' && p->n - p->i >= 4 && !memcmp(p->s + p->i, "true", 4)) {
        p->i += 4, out->type = BYML_BOOL, out->v.b = true, ok = true;
    } else if (c == 'f' && p->n - p->i >= 5 && !memcmp(p->s + p->i, "false", 5)) {
        p->i += 5, out->type = BYML_BOOL, out->v.b = false, ok = true;
    } else if (c == 'n' && p->n - p->i >= 4 && !memcmp(p->s + p->i, "null", 4)) {
        p->i += 4, ok = true;
    } else {
        size_t st = p->i;
        while (p->i < p->n && strchr("+-.0123456789eE", p->s[p->i])) p->i++;
        ok = number_node(p->s + st, p->i - st, out, false);
    }
done:
    p->depth--;
    if (!ok) byml_node_free(out);
    return ok;
}

bool bnp_json_parse(const char *s, size_t n, BymlNode *out) {
    P p = {s, n, 0, 0};
    if (n >= 3 && !memcmp(s, "\xEF\xBB\xBF", 3)) p.i = 3;  // (a UTF-8 BOM)
    if (!json_value(&p, out)) return false;
    json_ws(&p);
    if (p.i != p.n) return byml_node_free(out), false;
    return true;
}

// ------------------------------------------------------------------ YAML (oead's)
static bool at_eol(P *p) { return p->i >= p->n || p->s[p->i] == '\n' || p->s[p->i] == '\r'; }
static void skip_sp(P *p) { while (p->i < p->n && (p->s[p->i] == ' ' || p->s[p->i] == '\t')) p->i++; }
static void next_line(P *p) {
    while (p->i < p->n && p->s[p->i] != '\n') p->i++;
    if (p->i < p->n) p->i++;
}
static size_t line_start(P *p, size_t at) {
    while (at > 0 && p->s[at - 1] != '\n') at--;
    return at;
}
// moves past blank and comment lines (and a "---" document start) to the next line with content: its indent, or -1 at
// the end. p->i is left at that line's start.
static int next_content(P *p) {
    for (;;) {
        size_t ls = p->i;
        int ind = 0;
        while (p->i < p->n && p->s[p->i] == ' ') p->i++, ind++;
        if (p->i >= p->n) return -1;
        char c = p->s[p->i];
        if (c == '\n' || c == '\r' || c == '#' || (ind == 0 && p->n - p->i >= 3 && !memcmp(p->s + p->i, "---", 3))) {
            next_line(p);
            continue;
        }
        p->i = ls;
        return ind;
    }
}
static bool seq_dash(P *p) {  // "- " or "-" at the line's end
    return peek(p) == '-' && (p->i + 1 >= p->n || p->s[p->i + 1] == ' ' || p->s[p->i + 1] == '\n' || p->s[p->i + 1] == '\r');
}

static bool quoted(P *p, Str *out) {
    char q = p->s[p->i++];
    while (p->i < p->n) {
        char c = p->s[p->i++];
        if (c == q) {
            if (q == '\'' && p->i < p->n && p->s[p->i] == '\'') { p->i++; if (!str_put(out, "'", 1)) return false; continue; }
            return str_put(out, "", 0);
        }
        if (c == '\r') continue;
        if (c == '\n') {  // (a folded line: the break and the next line's indent are one space)
            while (out->n && (out->p[out->n - 1] == ' ' || out->p[out->n - 1] == '\t')) out->n--;
            while (p->i < p->n && (p->s[p->i] == ' ' || p->s[p->i] == '\t')) p->i++;
            if (!str_put(out, " ", 1)) return false;
            continue;
        }
        if (q == '"' && c == '\\') {
            if (p->i >= p->n) return false;
            char e = p->s[p->i++], r;
            switch (e) {
            case 'n': r = '\n'; break;
            case 't': r = '\t'; break;
            case 'r': r = '\r'; break;
            case '0': r = 0; break;
            case 'a': r = '\a'; break;
            case 'b': r = '\b'; break;
            case 'e': r = 27; break;
            case 'x': {
                int h1 = p->i + 1 < p->n ? hexval(p->s[p->i]) : -1, h2 = h1 >= 0 ? hexval(p->s[p->i + 1]) : -1;
                if (h2 < 0) return false;
                p->i += 2;
                if (!str_utf8(out, (uint32_t)(h1 << 4 | h2))) return false;
                continue;
            }
            case 'u': if (!read_u(p, out)) return false; continue;
            case '\n':
                while (p->i < p->n && (p->s[p->i] == ' ' || p->s[p->i] == '\t')) p->i++;
                continue;
            default: r = e; break;
            }
            if (!str_put(out, &r, 1)) return false;
            continue;
        }
        if (!str_put(out, &c, 1)) return false;
    }
    return false;
}

static bool scalar_node(const char *t, size_t len, const char *tag, BymlNode *out) {
    node_null(out);
    if (tag && *tag) {
        if (!strcmp(tag, "!u") || !strcmp(tag, "!l") || !strcmp(tag, "!ul")) {
            BymlNode v;
            if (!number_node(t, len, &v, true) || v.type == BYML_DOUBLE) return false;
            int64_t s = v.type == BYML_INT ? v.v.i : v.type == BYML_INT64 ? v.v.i64 : (int64_t)v.v.u64;
            if (!strcmp(tag, "!u")) out->type = BYML_UINT, out->v.u = (uint32_t)s;
            else if (!strcmp(tag, "!l")) out->type = BYML_INT64, out->v.i64 = s;
            else out->type = BYML_UINT64, out->v.u64 = v.type == BYML_UINT64 ? v.v.u64 : (uint64_t)s;
            return true;
        }
        if (!strcmp(tag, "!f64")) {
            BymlNode v;
            if (!scalar_node(t, len, NULL, &v)) return false;
            double d = v.type == BYML_FLOAT ? v.v.f : v.type == BYML_INT ? v.v.i : v.type == BYML_INT64 ? (double)v.v.i64 : NAN;
            byml_node_free(&v);
            out->type = BYML_DOUBLE, out->v.d = d;
            return true;
        }
        return node_string(out, t, len);  // (!!str and others)
    }
    if ((len == 4 && !memcmp(t, "true", 4)) || (len == 5 && !memcmp(t, "false", 5)))
        return out->type = BYML_BOOL, out->v.b = len == 4, true;
    if ((len == 4 && !memcmp(t, "null", 4)) || (len == 1 && t[0] == '~')) return true;
    static const struct { const char *s; double v; } special[] = {
        {".inf", INFINITY}, {"+.inf", INFINITY}, {"-.inf", -INFINITY}, {".nan", NAN}, {".Inf", INFINITY}, {"-.Inf", -INFINITY},
        {".NaN", NAN}};
    for (size_t k = 0; k < sizeof special / sizeof *special; k++)
        if (strlen(special[k].s) == len && !memcmp(special[k].s, t, len)) return out->type = BYML_FLOAT, out->v.f = (float)special[k].v, true;
    BymlNode v;
    if (len && number_node(t, len, &v, true)) {
        if (v.type == BYML_DOUBLE) out->type = BYML_FLOAT, out->v.f = (float)v.v.d;
        else if (v.type == BYML_UINT64) return node_string(out, t, len);
        else *out = v;
        return true;
    }
    return node_string(out, t, len);
}

static bool flow_value(P *p, BymlNode *out);

// a flow scalar (a key too): quoted, or plain up to , ] } or (a key) ':'
static bool flow_scalar(P *p, BymlNode *out, bool key) {
    node_null(out);
    char tag[8] = "";
    if (peek(p) == '!') {
        size_t k = 0;
        while (p->i < p->n && p->s[p->i] != ' ' && k + 1 < sizeof tag) tag[k++] = p->s[p->i++];
        tag[k] = 0;
        skip_sp(p);
    }
    if (peek(p) == '\'' || peek(p) == '"') {
        Str s = {0};
        bool ok = quoted(p, &s) && node_string(out, s.p ? s.p : "", s.n);
        free(s.p);
        return ok;
    }
    size_t st = p->i;
    while (p->i < p->n) {
        char c = p->s[p->i];
        if (c == ',' || c == ']' || c == '}' || c == '\n' || c == '\r') break;
        if (key && c == ':' && (p->i + 1 >= p->n || strchr(" ,]}\r\n", p->s[p->i + 1]))) break;
        p->i++;
    }
    size_t e = p->i;
    while (e > st && (p->s[e - 1] == ' ' || p->s[e - 1] == '\t')) e--;
    if (key) return node_string(out, p->s + st, e - st);
    return scalar_node(p->s + st, e - st, tag, out);
}

static void flow_ws(P *p) {
    while (p->i < p->n && strchr(" \t\r\n", p->s[p->i])) p->i++;
}

static bool flow_value(P *p, BymlNode *out) {
    node_null(out);
    flow_ws(p);
    if (++p->depth > MAX_DEPTH) return false;
    bool ok = false;
    int c = peek(p);
    if (c == '{') {
        p->i++;
        node_hash(out);
        for (;;) {
            flow_ws(p);
            if (peek(p) == '}') { p->i++; ok = true; break; }
            BymlNode k, v;
            if (!flow_scalar(p, &k, true) || k.type != BYML_STRING) { byml_node_free(&k); break; }
            flow_ws(p);
            if (peek(p) == ':') {
                p->i++;
                flow_ws(p);
                if (peek(p) == ',' || peek(p) == '}') node_string(&v, "", 0);
                else if (!flow_value(p, &v)) { byml_node_free(&k), byml_node_free(&v); break; }
            } else node_null(&v);
            bool put = byml_hash_put(out, k.v.str, &v);
            byml_node_free(&k), byml_node_free(&v);
            if (!put) break;
            flow_ws(p);
            if (peek(p) == ',') { p->i++; continue; }
            if (peek(p) == '}') { p->i++; ok = true; }
            break;
        }
    } else if (c == '[') {
        p->i++;
        node_array(out);
        for (;;) {
            flow_ws(p);
            if (peek(p) == ']') { p->i++; ok = true; break; }
            BymlNode v;
            if (!flow_value(p, &v)) { byml_node_free(&v); break; }
            if (!arr_push(out, &v)) break;
            flow_ws(p);
            if (peek(p) == ',') { p->i++; continue; }
            if (peek(p) == ']') { p->i++; ok = true; }
            break;
        }
    } else {
        ok = flow_scalar(p, out, false);
    }
    p->depth--;
    if (!ok) byml_node_free(out);
    return ok;
}

// a value on the rest of this line: a flow collection, a quoted or plain scalar (plain: to the line's end or a " #")
static bool inline_value(P *p, BymlNode *out) {
    skip_sp(p);
    node_null(out);
    char tag[8] = "";
    if (peek(p) == '!') {
        size_t k = 0;
        while (p->i < p->n && p->s[p->i] != ' ' && !at_eol(p) && k + 1 < sizeof tag) tag[k++] = p->s[p->i++];
        tag[k] = 0;
        skip_sp(p);
    }
    int c = peek(p);
    if (!tag[0] && (c == '{' || c == '[')) return flow_value(p, out);
    if (c == '\'' || c == '"') {
        Str s = {0};
        bool ok = quoted(p, &s);
        if (ok) ok = tag[0] ? scalar_node(s.p ? s.p : "", s.n, tag, out) : node_string(out, s.p ? s.p : "", s.n);
        free(s.p);
        return ok;
    }
    size_t st = p->i;
    while (!at_eol(p) && !(p->s[p->i] == '#' && p->i > st && p->s[p->i - 1] == ' ')) p->i++;
    size_t e = p->i;
    while (e > st && (p->s[e - 1] == ' ' || p->s[e - 1] == '\t')) e--;
    return scalar_node(p->s + st, e - st, tag, out);
}

// where "key:" ends on this line (the index just past the ':'), or 0 when the line holds no mapping key
static size_t key_end(P *p) {
    size_t i = p->i;
    if (i < p->n && (p->s[i] == '\'' || p->s[i] == '"')) {
        char q = p->s[i++];
        while (i < p->n && p->s[i] != '\n') {
            if (p->s[i] == q) {
                if (q == '\'' && i + 1 < p->n && p->s[i + 1] == '\'') { i += 2; continue; }
                break;
            }
            if (q == '"' && p->s[i] == '\\') i++;
            i++;
        }
        if (i >= p->n || p->s[i] != q) return 0;
        i++;
        while (i < p->n && p->s[i] == ' ') i++;
        return i < p->n && p->s[i] == ':' && (i + 1 >= p->n || strchr(" \r\n", p->s[i + 1])) ? i + 1 : 0;
    }
    if (i < p->n && strchr("{[-#!", p->s[i]) && !(p->s[i] == '-' && i + 1 < p->n && p->s[i + 1] != ' ')) return 0;
    for (; i < p->n && p->s[i] != '\n' && p->s[i] != '\r'; i++)
        if (p->s[i] == ':' && (i + 1 >= p->n || strchr(" \r\n", p->s[i + 1]))) return i + 1;
    return 0;
}

static bool block_node(P *p, int min_indent, BymlNode *out);

static bool block_seq(P *p, int ind, BymlNode *out) {
    node_array(out);
    for (;;) {
        int li = next_content(p);
        if (li != ind) break;
        p->i += (size_t)li;
        if (!seq_dash(p)) { p->i = line_start(p, p->i); break; }
        p->i++;
        skip_sp(p);
        BymlNode item;
        bool ok;
        if (at_eol(p)) {
            next_line(p);
            size_t save = p->i;
            int ni = next_content(p);
            p->i = save;
            if (ni > ind) ok = block_node(p, ind + 1, &item);
            else ok = node_string(&item, "", 0);
        } else if (key_end(p)) {  // "- key: value" - a mapping whose keys sit at this column
            ok = block_node(p, (int)(p->i - line_start(p, p->i)), &item);
        } else {
            ok = inline_value(p, &item);
            next_line(p);
        }
        if (!ok) return byml_node_free(&item), byml_node_free(out), false;
        if (!arr_push(out, &item)) return byml_node_free(out), false;
    }
    return true;
}

// a mapping whose first key starts at p->i (column ind)
static bool block_map(P *p, int ind, BymlNode *out) {
    node_hash(out);
    for (;;) {
        size_t ke = key_end(p);
        if (!ke) return byml_node_free(out), false;
        BymlNode k;
        bool ok;
        if (peek(p) == '\'' || peek(p) == '"') {
            Str s = {0};
            ok = quoted(p, &s) && node_string(&k, s.p ? s.p : "", s.n);
            free(s.p);
        } else {
            size_t e = ke - 1;
            while (e > p->i && p->s[e - 1] == ' ') e--;
            ok = node_string(&k, p->s + p->i, e - p->i);
        }
        if (!ok) return byml_node_free(out), false;
        p->i = ke;
        skip_sp(p);
        BymlNode v;
        if (at_eol(p) || peek(p) == '#') {
            next_line(p);
            size_t save = p->i;
            int ni = next_content(p);
            bool dash = false;
            if (ni == ind) { p->i += (size_t)ni; dash = seq_dash(p); }
            p->i = save;
            if (ni > ind) ok = block_node(p, ind + 1, &v);
            else if (ni == ind && dash) ok = block_seq(p, ind, &v);  // (a sequence at its key's own indent)
            else ok = node_string(&v, "", 0);
        } else {
            ok = inline_value(p, &v);
            next_line(p);
        }
        if (!ok || !byml_hash_put(out, k.v.str, &v)) return byml_node_free(&k), byml_node_free(&v), byml_node_free(out), false;
        byml_node_free(&k), byml_node_free(&v);
        int li = next_content(p);
        if (li != ind) break;
        p->i += (size_t)li;
        if (seq_dash(p)) { p->i = line_start(p, p->i); break; }  // (the parent sequence's next item)
    }
    return true;
}

// the node starting at the next content line, indented at least min_indent (p->i: at a line's start, or - for a
// mapping inside "- " - at its first key)
static bool block_node(P *p, int min_indent, BymlNode *out) {
    node_null(out);
    if (++p->depth > MAX_DEPTH) return false;
    bool ok;
    size_t ls = line_start(p, p->i);
    int ind;
    if (p->i > ls) ind = (int)(p->i - ls);  // (mid-line: the "- key:" case)
    else {
        ind = next_content(p);
        if (ind < 0 || ind < min_indent) { p->depth--; return node_string(out, "", 0); }
        p->i += (size_t)ind;
    }
    if (seq_dash(p)) {
        p->i = line_start(p, p->i);
        ok = block_seq(p, ind, out);
    } else if (key_end(p)) {
        ok = block_map(p, ind, out);
    } else {
        ok = inline_value(p, out);
        next_line(p);
    }
    p->depth--;
    return ok;
}

bool bnp_yaml_parse(const char *s, size_t n, BymlNode *out) {
    if (n >= 3 && !memcmp(s, "\xEF\xBB\xBF", 3)) s += 3, n -= 3;  // (a UTF-8 BOM)
    P p = {s, n, 0, 0};
    if (!block_node(&p, 0, out)) return false;
    if (next_content(&p) >= 0) return byml_node_free(out), false;  // (text the tree didn't take)
    return true;
}
