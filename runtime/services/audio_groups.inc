// Included by fs.c. The game loads these gains from Bootup.pack at startup. Only the small
// audio group table is copied; reads of the rest of the archive keep using the selected RomFS.
enum AudioGroupKind { AG_UNCHANGED, AG_MUSIC, AG_EFFECTS };

typedef struct {
    const uint8_t *data;
    uint32_t string_start, string_end, count;
    uint32_t param[512];
    enum AudioGroupKind kind[512];
    bool seen[512];
} AudioGroupTable;

static uint32_t audio_u32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static bool audio_group_tree(AudioGroupTable *table, uint32_t at, uint32_t limit, unsigned depth,
                             enum AudioGroupKind inherited, uint32_t *next) {
    const uint8_t *d = table->data;
    if (depth > 32 || at > limit || limit - at < 12) return false;
    uint32_t span = audio_u32(d + at), id = audio_u32(d + at + 4), children = audio_u32(d + at + 8);
    if (span < 12 || span > limit - at || id >= table->count || table->seen[id] || children > (span - 12) / 12)
        return false;
    uint32_t name_offset = audio_u32(d + table->param[id]);
    if (name_offset >= table->string_end - table->string_start) return false;
    uint32_t name_at = table->string_start + name_offset;
    const char *name = (const char *)d + name_at;
    if (!memchr(name, 0, table->string_end - name_at)) return false;

    enum AudioGroupKind kind = inherited;
    if (!strcmp(name, "Bgm") || !strcmp(name, "DemoBgm")) kind = AG_MUSIC;
    if (!strcmp(name, "World") || !strcmp(name, "System") || !strcmp(name, "Fanfare")) kind = AG_EFFECTS;
    table->seen[id] = true;
    table->kind[id] = kind;
    uint32_t end = at + span, child = at + 12;
    for (uint32_t i = 0; i < children; i++)
        if (!audio_group_tree(table, child, end, depth + 1, kind, &child)) return false;
    if (child != end) return false;
    *next = end;
    return true;
}

static bool audio_group_apply(uint8_t *d, uint32_t size, float music, float effects) {
    if (size < 24 || memcmp(d, "AGST\xff\xfe\x02\x00", 8)) return false;
    uint32_t end = audio_u32(d + 8), tree = audio_u32(d + 12), group = audio_u32(d + 16), strings = audio_u32(d + 20);
    if (end > size || tree < 24 || tree > group || group > strings || strings > end ||
        group - tree < 24 || strings - group < 12 || end - strings < 8 ||
        memcmp(d + tree, "TREE", 4) || memcmp(d + group, "GRP ", 4) || memcmp(d + strings, "STRG", 4))
        return false;
    uint32_t count = audio_u32(d + group + 8), string_size = audio_u32(d + strings + 4);
    AudioGroupTable table = {.data = d, .count = count, .string_start = strings + 8};
    if (!count || count > sizeof table.param / sizeof table.param[0] ||
        count > (strings - group - 12) / 4 || string_size > end - table.string_start)
        return false;
    table.string_end = table.string_start + string_size;

    uint32_t params_start = group + 12 + count * 4;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t pos = audio_u32(d + group + 12 + i * 4);
        if (pos < params_start || pos > strings || strings - pos < 20 ||
            (i && pos < table.param[i - 1] + 20)) return false;
        table.param[i] = pos;
    }

    uint32_t next = 0;
    if (!audio_group_tree(&table, tree + 12, group, 0, AG_UNCHANGED, &next) || next != group) return false;
    bool has_music = false, has_effects = false;
    for (uint32_t i = 0; i < count; i++) {
        has_music |= table.kind[i] == AG_MUSIC;
        has_effects |= table.kind[i] == AG_EFFECTS;
    }
    if (!has_music || !has_effects) return false;

    for (uint32_t i = 0; i < count; i++) {
        if (table.kind[i] == AG_UNCHANGED) continue;
        uint8_t *p = d + table.param[i] + 0x10;
        float gain = table.kind[i] == AG_MUSIC ? music : effects;
        float original;
        memcpy(&original, p, sizeof original);
        if (isfinite(original) && original >= 0.0f && gain != 1.0f) {
            float scaled = original * gain;
            memcpy(p, &scaled, sizeof scaled);
        }
    }
    return true;
}

static bool audio_group_location(const uint8_t *meta, uint32_t meta_size, uint64_t pack_size, uint64_t *member,
                                 uint32_t *member_size) {
    const char name[] = "Sound/Group/GroupSetting.bagst";
    if (meta_size < 0x20 || memcmp(meta, "SARC\x14\x00\xff\xfe", 8) ||
        audio_u32(meta + 12) != meta_size || memcmp(meta + 0x14, "SFAT\x0c\x00", 6)) return false;
    uint32_t count = (uint32_t)meta[0x1a] | (uint32_t)meta[0x1b] << 8;
    uint32_t sfnt = 0x20 + count * 16;
    if (sfnt + 8 > meta_size || memcmp(meta + sfnt, "SFNT", 4)) return false;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *node = meta + 0x20 + i * 16;
        uint32_t flags = audio_u32(node + 4), path = sfnt + 8 + (flags & 0x00ffffffu) * 4;
        if (!(flags & 0x01000000u) || path > meta_size || meta_size - path < sizeof name ||
            memcmp(meta + path, name, sizeof name)) continue;
        uint32_t start = audio_u32(node + 8), end = audio_u32(node + 12);
        if (start >= end || (uint64_t)meta_size + end > pack_size) return false;
        *member = (uint64_t)meta_size + start;
        *member_size = end - start;
        return true;
    }
    return false;
}

static void audio_group_prepare(int fd) {
    const int music = g_settings.music_volume, effects = g_settings.effects_volume;
    if (music == 100 && effects == 100) return;
    for (int i = 0; i < rom_nfiles; i++) {
        const RomFile *record = &rom_files[i];
        if (strcmp(record->path, "Pack/Bootup.pack")) continue;
        uint64_t offset = record->off, size = record->size;
        if (ov_meta && (uint64_t)record->meta + 24 <= ov_meta_size) {
            uint64_t relative;
            memcpy(&relative, ov_meta + record->meta + 8, 8);
            memcpy(&size, ov_meta + record->meta + 16, 8);
            offset = rom_data_off + relative;
        }
        uint8_t header[32];
        if (size < sizeof header || romfs_read(fd, header, sizeof header, offset) != sizeof header) break;
        uint32_t meta_size = audio_u32(header + 12);
        if (meta_size < sizeof header || meta_size > size || meta_size > 4u * 1024u * 1024u) break;

        uint8_t *meta = malloc(meta_size);
        if (!meta) break;
        uint64_t member = 0;
        uint32_t member_size = 0;
        bool found = romfs_read(fd, meta, meta_size, offset) == meta_size &&
                     audio_group_location(meta, meta_size, size, &member, &member_size);
        free(meta);
        if (!found || member_size > 512u * 1024u) break;

        uint8_t *groups = malloc(member_size);
        if (!groups) break;
        if (romfs_read(fd, groups, member_size, offset + member) == member_size &&
            audio_group_apply(groups, member_size, music / 100.0f, effects / 100.0f)) {
            R->audio_groups = (Patch){offset + member, member_size, groups};
            LOG("[audio] applied game volumes: music %d%%, effects %d%%\n", music, effects);
            return;
        }
        free(groups);
        break;
    }
    LOG("[audio] separate volumes unavailable: no supported audio group table in Bootup.pack\n");
}
