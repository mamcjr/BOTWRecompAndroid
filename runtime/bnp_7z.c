// A .bnp's 7z archive unpacked to a folder (runtime/bnp.c bnp_unpack), with the LZMA SDK's 7z reader (third_party/lzma,
// public domain). A folder (7z's solid block) of one LZMA / LZMA2 coder - what BCML writes - is decoded as a stream,
// file after file, so a big mod never needs its whole block in memory; anything else goes through SzArEx_Extract.
#include "bnp.h"

#include "7z.h"
#include "7zAlloc.h"
#include "7zCrc.h"
#include "7zFile.h"
#include "Lzma2Dec.h"
#include "LzmaDec.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

bool bnp_7z_extract(const char *archive, const char *dest, char *why, size_t why_size);

static const ISzAlloc g_alloc = {SzAlloc, SzFree};
static const ISzAlloc g_alloc_temp = {SzAllocTemp, SzFreeTemp};

static bool fail(char *why, size_t n, const char *fmt, ...) {
    if (why && n) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(why, n, fmt, ap);
        va_end(ap);
    }
    return false;
}

static bool mkdirs(const char *dir) {
    char p[1400];
    snprintf(p, sizeof p, "%s", dir);
    for (char *s = p + 1; *s; s++) {
        if (*s != '/') continue;
        *s = 0;
        if (mkdir(p, 0755) && errno != EEXIST) return false;
        *s = '/';
    }
    return !mkdir(p, 0755) || errno == EEXIST;
}

// the entry's name as a relative UTF-8 path (slashes); false for names that would leave the folder
static bool entry_path(const CSzArEx *db, UInt32 i, char *out, size_t cap) {
    size_t len = SzArEx_GetFileNameUtf16(db, i, NULL);
    UInt16 *u = malloc(sizeof *u * (len ? len : 1));
    if (!u) return false;
    SzArEx_GetFileNameUtf16(db, i, u);
    size_t o = 0;
    for (size_t k = 0; k < len && u[k]; k++) {
        uint32_t cp = u[k];
        if (cp >= 0xD800 && cp < 0xDC00 && k + 1 < len && u[k + 1] >= 0xDC00 && u[k + 1] < 0xE000)
            cp = 0x10000 + ((cp - 0xD800) << 10) + (u[++k] - 0xDC00);
        if (cp == '\\') cp = '/';
        char b[4];
        size_t n;
        if (cp < 0x80) b[0] = (char)cp, n = 1;
        else if (cp < 0x800) b[0] = (char)(0xC0 | cp >> 6), b[1] = (char)(0x80 | (cp & 0x3F)), n = 2;
        else if (cp < 0x10000) b[0] = (char)(0xE0 | cp >> 12), b[1] = (char)(0x80 | (cp >> 6 & 0x3F)), b[2] = (char)(0x80 | (cp & 0x3F)), n = 3;
        else b[0] = (char)(0xF0 | cp >> 18), b[1] = (char)(0x80 | (cp >> 12 & 0x3F)), b[2] = (char)(0x80 | (cp >> 6 & 0x3F)),
             b[3] = (char)(0x80 | (cp & 0x3F)), n = 4;
        if (o + n + 1 > cap) { free(u); return false; }
        memcpy(out + o, b, n), o += n;
    }
    free(u);
    out[o] = 0;
    if (!o || out[0] == '/' || strchr(out, ':')) return false;
    for (const char *s = out; s; s = strchr(s, '/') ? strchr(s, '/') + 1 : NULL)  // (no ".." part)
        if (s[0] == '.' && s[1] == '.' && (s[2] == '/' || !s[2])) return false;
    return true;
}

static FILE *open_out(const char *dest, const char *rel, char *path, size_t cap) {
    snprintf(path, cap, "%s/%s", dest, rel);
    char dir[1400];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0, mkdirs(dir);
    return fopen(path, "wb");
}

// ---- a streamed folder: one LZMA or LZMA2 coder over one packed stream
typedef struct {
    bool lzma2;
    CLzmaDec lz;
    CLzma2Dec lz2;
    UInt64 in_left;  // packed bytes not read yet
    bool ready;
} Stream;

static bool stream_open(CSzArEx *db, ILookInStreamPtr in, UInt32 f, Stream *s) {
    memset(s, 0, sizeof *s);
    const CSzAr *p = &db->db;
    CSzFolder folder;
    CSzData sd;
    sd.Data = p->CodersData + p->FoCodersOffsets[f];
    sd.Size = p->FoCodersOffsets[(size_t)f + 1] - p->FoCodersOffsets[f];
    if (SzGetNextFolderItem(&folder, &sd) != SZ_OK || sd.Size || folder.NumCoders != 1 || folder.NumPackStreams != 1) return false;
    const CSzCoderInfo *c = &folder.Coders[0];
    const Byte *props = p->CodersData + p->FoCodersOffsets[f] + c->PropsOffset;
    UInt32 pi = p->FoStartPackStreamIndex[f];
    UInt64 pos = db->dataPos + p->PackPositions[pi];
    s->in_left = p->PackPositions[pi + 1] - p->PackPositions[pi];
    if (LookInStream_SeekTo(in, pos) != SZ_OK) return false;
    if (c->MethodID == 0x030101) {
        LzmaDec_CONSTRUCT(&s->lz)
        if (LzmaDec_Allocate(&s->lz, props, c->PropsSize, &g_alloc) != SZ_OK) return false;
        LzmaDec_Init(&s->lz);
    } else if (c->MethodID == 0x21 && c->PropsSize == 1) {
        s->lzma2 = true;
        Lzma2Dec_CONSTRUCT(&s->lz2)
        if (Lzma2Dec_Allocate(&s->lz2, props[0], &g_alloc) != SZ_OK) return false;
        Lzma2Dec_Init(&s->lz2);
    } else {
        return false;
    }
    s->ready = true;
    return true;
}

static void stream_close(Stream *s) {
    if (!s->ready) return;
    if (s->lzma2) Lzma2Dec_Free(&s->lz2, &g_alloc);
    else LzmaDec_Free(&s->lz, &g_alloc);
    s->ready = false;
}

// the next `size` bytes of the folder into f (and its CRC)
static bool stream_copy(Stream *s, ILookInStreamPtr in, UInt64 size, FILE *f, UInt32 *crc) {
    static Byte out[1 << 16];
    *crc = CRC_INIT_VAL;
    while (size) {
        const void *buf = NULL;
        size_t look = 1 << 16;
        if (look > s->in_left) look = (size_t)s->in_left;
        if (ILookInStream_Look(in, &buf, &look) != SZ_OK) return false;
        SizeT in_n = look, out_n = size < sizeof out ? (SizeT)size : sizeof out;
        ELzmaStatus st;
        SRes r = s->lzma2 ? Lzma2Dec_DecodeToBuf(&s->lz2, out, &out_n, buf, &in_n, LZMA_FINISH_ANY, &st)
                          : LzmaDec_DecodeToBuf(&s->lz, out, &out_n, buf, &in_n, LZMA_FINISH_ANY, &st);
        if (r != SZ_OK) return false;
        if (ILookInStream_Skip(in, in_n) != SZ_OK) return false;
        s->in_left -= in_n;
        if (!out_n && !in_n) return false;  // (the stream ended before the file did)
        if (out_n && fwrite(out, 1, out_n, f) != out_n) return false;
        *crc = CrcUpdate(*crc, out, out_n);
        size -= out_n;
    }
    *crc = CRC_GET_DIGEST(*crc);
    return true;
}

bool bnp_7z_extract(const char *archive, const char *dest, char *why, size_t why_size) {
    static bool crc_ready;
    if (!crc_ready) CrcGenerateTable(), crc_ready = true;
    CFileInStream file;
    CLookToRead2 look;
    CSzArEx db;
    if (InFile_Open(&file.file, archive)) return fail(why, why_size, "Could not open the file.");
    FileInStream_CreateVTable(&file);
    file.wres = 0;
    LookToRead2_CreateVTable(&look, False);
    look.buf = ISzAlloc_Alloc(&g_alloc, 1 << 18);
    look.bufSize = 1 << 18;
    look.realStream = &file.vt;
    LookToRead2_INIT(&look)
    SzArEx_Init(&db);
    bool ok = look.buf != NULL;
    if (!ok) fail(why, why_size, "Out of memory.");
    if (ok && SzArEx_Open(&db, &look.vt, &g_alloc, &g_alloc_temp) != SZ_OK)
        ok = fail(why, why_size, "This is not a .bnp file (a 7z archive), or it is damaged.");
    UInt32 block = 0xFFFFFFFF, cur_folder = 0xFFFFFFFF;
    Byte *whole = NULL;
    size_t whole_size = 0;
    Stream s = {0};
    bool streamed = false;
    for (UInt32 i = 0; ok && i < db.NumFiles; i++) {
        char rel[1024], path[1400];
        if (!entry_path(&db, i, rel, sizeof rel)) { ok = fail(why, why_size, "The archive has a file with an unsafe name."); break; }
        if (SzArEx_IsDir(&db, i)) {
            snprintf(path, sizeof path, "%s/%s", dest, rel);
            if (!mkdirs(path)) ok = fail(why, why_size, "Could not create %s.", rel);
            continue;
        }
        UInt64 size = SzArEx_GetFileSize(&db, i);
        UInt32 folder = db.FileToFolder[i];
        FILE *f = open_out(dest, rel, path, sizeof path);
        if (!f) { ok = fail(why, why_size, "Could not write %s.", rel); break; }
        if (folder != (UInt32)-1 && size) {
            if (folder != cur_folder) {
                stream_close(&s);
                cur_folder = folder;
                streamed = db.FolderToFile[folder] == i && stream_open(&db, &look.vt, folder, &s);
            }
            if (streamed) {
                UInt32 crc;
                if (!stream_copy(&s, &look.vt, size, f, &crc)) ok = fail(why, why_size, "The archive is damaged (%s).", rel);
                else if (SzBitWithVals_Check(&db.CRCs, i) && crc != db.CRCs.Vals[i]) ok = fail(why, why_size, "The archive is damaged (%s: CRC).", rel);
            } else {  // (another coder chain: the folder decoded whole)
                size_t offset = 0, got = 0;
                if (SzArEx_Extract(&db, &look.vt, i, &block, &whole, &whole_size, &offset, &got, &g_alloc, &g_alloc_temp) != SZ_OK)
                    ok = fail(why, why_size, "The archive could not be unpacked (%s).", rel);
                else if (fwrite(whole + offset, 1, got, f) != got)
                    ok = fail(why, why_size, "Could not write %s.", rel);
            }
        }
        if (fclose(f) && ok) ok = fail(why, why_size, "Could not write %s.", rel);
    }
    stream_close(&s);
    ISzAlloc_Free(&g_alloc, whole);
    SzArEx_Free(&db, &g_alloc);
    ISzAlloc_Free(&g_alloc, look.buf);
    File_Close(&file.file);
    return ok;
}
