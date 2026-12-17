// Unit tests for Wii U vs Switch mod detection in runtime/mods.c (#793).
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mods.h"

static void put_be16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}

// Build a minimal big-endian SARC with N entries of given payloads.
static size_t make_be_sarc(uint8_t *buf, size_t cap, int n, const char **payloads, const size_t *lens) {
    memset(buf, 0, cap);
    size_t hdr_sz = 20;
    size_t sfat_sz = 12 + (size_t)n * 16;
    size_t sfnt_sz = 8;
    size_t data_off = (hdr_sz + sfat_sz + sfnt_sz + 15) & ~15u;
    memcpy(buf, "SARC", 4);
    put_be16(buf + 4, (uint16_t)hdr_sz);
    buf[6] = 0xFE; buf[7] = 0xFF;  // BE BOM
    put_be32(buf + 12, (uint32_t)data_off);
    memcpy(buf + hdr_sz, "SFAT", 4);
    put_be16(buf + hdr_sz + 4, 12);
    put_be16(buf + hdr_sz + 6, (uint16_t)n);
    memcpy(buf + hdr_sz + sfat_sz, "SFNT", 4);
    put_be16(buf + hdr_sz + sfat_sz + 4, 8);
    size_t cur = 0;
    for (int i = 0; i < n; i++) {
        uint8_t *node = buf + hdr_sz + 12 + (size_t)i * 16;
        put_be32(node + 8, (uint32_t)cur);
        put_be32(node + 12, (uint32_t)(cur + lens[i]));
        assert(data_off + cur + lens[i] <= cap);
        memcpy(buf + data_off + cur, payloads[i], lens[i]);
        cur = (cur + lens[i] + 15) & ~15u;
    }
    size_t total = data_off + cur;
    put_be32(buf + 8, (uint32_t)total);
    return total;
}

int main(void) {
    uint8_t buf[1024];

    // 1. Little-endian Switch SARC: allowed
    uint8_t le_sarc[16] = {'S','A','R','C', 0x14,0x00, 0xFF,0xFE};
    assert(!mods_wiiu_file("Actor/Pack/Weapon_Sword_001.sbactorpack", le_sarc, sizeof le_sarc));

    // 2. Truncated BE SARC (only 64 bytes, entries unreadable): rejected conservatively
    uint8_t short_be[16] = {'S','A','R','C', 0x00,0x14, 0xFE,0xFF};
    assert(mods_wiiu_file("Actor/Pack/Weapon_Sword_001.sbactorpack", short_be, sizeof short_be));

    // 3. BE SARC with only AAMP entries (e.g. Infinite Durability Weapon_*.sbactorpack, #793): allowed
    {
        const char *p[] = {"AAMP\x02\x00\x00\x00weapon", "AAMP\x02\x00\x00\x00param"};
        size_t l[] = {14, 13};
        size_t n = make_be_sarc(buf, sizeof buf, 2, p, l);
        assert(!mods_wiiu_file("Actor/Pack/Weapon_Sword_001.sbactorpack", buf, n));
    }

    // 4. BE SARC with AAMP + XML + empty entry: allowed
    {
        const char *p[] = {"AAMP\x02\x00\x00\x00", "<?xml version=\"1.0\"?>", ""};
        size_t l[] = {8, 21, 0};
        size_t n = make_be_sarc(buf, sizeof buf, 3, p, l);
        assert(!mods_wiiu_file("Actor/Pack/Weapon_Bow_001.sbactorpack", buf, n));
    }

    // 5. BE SARC containing a Wii U BYML ("BY\0\2"): rejected
    {
        const char *p[] = {"AAMP\x02\x00\x00\x00", "BY\x00\x02\x00\x00\x00\x10"};
        size_t l[] = {8, 8};
        size_t n = make_be_sarc(buf, sizeof buf, 2, p, l);
        assert(mods_wiiu_file("Actor/Pack/Armor_001.sbactorpack", buf, n));
    }

    // 6. BE SARC containing Wii U BFRES / Gfx2: rejected
    {
        const char *p[] = {"FRES\x04\x05\x00\x03\xFE\xFF"};
        size_t l[] = {10};
        size_t n = make_be_sarc(buf, sizeof buf, 1, p, l);
        assert(mods_wiiu_file("Model/Armor_001.sbfres", buf, n));
    }

    // 7. Standalone Wii U / Switch formats unchanged
    uint8_t by_wiiu[8] = {'B','Y',0,2,0,0,0,0};
    uint8_t yb_sw[8]   = {'Y','B',2,0,0,0,0,0};
    uint8_t gfx2[8]    = {'G','f','x','2',0,0,0,0};
    assert(mods_wiiu_file("Actor/ActorInfo.product.sbyml", by_wiiu, sizeof by_wiiu));
    assert(!mods_wiiu_file("Actor/ActorInfo.product.sbyml", yb_sw, sizeof yb_sw));
    assert(mods_wiiu_file("Model/Tex.sbfres", gfx2, sizeof gfx2));
    assert(mods_wiiu_file("Model/Link.Tex1.sbfres", yb_sw, sizeof yb_sw));

    printf("test_mods_wiiu: ALL PASS\n");
    return 0;
}
