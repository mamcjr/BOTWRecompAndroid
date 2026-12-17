// runtime/ui/icon_cache.h on the PC (no Vulkan, no game files): the touch controls' item icon cache against the one
// it replaced, with loads and drops counted. Build and run (WSL or any host C++ compiler):
//   g++ -O1 -g -fsanitize=address,undefined -Iruntime/ui tools/test_icon_cache.cpp -o /tmp/test_icon_cache && /tmp/test_icon_cache
#include <assert.h>
#include <set>
#include <string>
#include <vector>

#include "icon_cache.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// The game's files as the test has them: name -> result
struct Fake {
    std::set<std::string> absent, flaky;  // flaky: ICON_RETRY until ready
    bool ready = true;
    uint64_t next = 1, loads = 0, uploads = 0, drops = 0, bytes = 144 * 144 * 4;
    std::set<uint64_t> live;
};
static IconLoad fake_load(void *p, const char *name) {
    Fake *f = (Fake *)p;
    f->loads++;
    if (!f->ready || f->flaky.count(name)) return {ICON_RETRY, 0, 0};
    if (f->absent.count(name)) return {ICON_ABSENT, 0, 0};
    uint64_t t = f->next++;
    f->live.insert(t);
    f->uploads++;
    return {ICON_OK, t, f->bytes};
}
static void fake_drop(void *p, uint64_t tex) {
    Fake *f = (Fake *)p;
    CHECK(f->live.erase(tex) == 1, "drop of a texture not live: %llu", (unsigned long long)tex);
    f->drops++;
}

// The cache before 15/12/2026 (touch_controls.mm item_icon): 64 names kept, later ones loaded on every call
struct Old { std::vector<std::pair<std::string, uint64_t>> c; int cap; };
static uint64_t old_get(Old &o, Fake &f, const char *name) {
    if (!name[0]) return 0;
    for (auto &e : o.c) if (e.first == name) return e.second;
    IconLoad r = fake_load(&f, name);
    uint64_t t = r.result == ICON_OK ? r.tex : 0;
    if ((int)o.c.size() < o.cap) o.c.push_back({name, t});
    return t;
}

static std::string nm(int i) { char b[32]; snprintf(b, sizeof b, "Weapon_Sword_%03d", i); return b; }

// Every OK entry holds exactly one live texture, the byte count matches
static void check_consistent(const IconCache &c, const Fake &f) {
    uint64_t ok = 0, bytes = 0;
    for (int i = 0; i < c.n; i++) {
        if (c.e[i].state != ICON_OK) continue;
        ok++, bytes += c.e[i].bytes;
        CHECK(f.live.count(c.e[i].tex), "entry tex not live");
    }
    CHECK(ok == f.live.size(), "live %zu vs ok entries %llu", f.live.size(), (unsigned long long)ok);
    CHECK(bytes == c.bytes, "bytes %llu vs %llu", (unsigned long long)c.bytes, (unsigned long long)bytes);
    int cap = c.cap > 0 && c.cap < ICON_CACHE_MAX ? c.cap : ICON_CACHE_MAX;
    CHECK(c.n <= cap, "entries %d > cap %d", c.n, cap);
}

int main() {
    // 1. The report's case: capacity 4, six valid names, then the sixth held for 600 frames
    {
        Fake fo; Old o{{}, 4};
        for (int i = 0; i < 6; i++) old_get(o, fo, nm(i).c_str());
        uint64_t before = fo.uploads;
        for (int fr = 0; fr < 600; fr++) old_get(o, fo, nm(5).c_str());
        uint64_t old_extra = fo.uploads - before;
        Fake f; IconCache c = {}; c.cap = 4;
        uint64_t frame = 1;
        for (int i = 0; i < 6; i++) icon_cache_get(&c, nm(i).c_str(), frame++, 0, 1, fake_load, fake_drop, &f);
        before = f.uploads;
        for (int fr = 0; fr < 600; fr++) icon_cache_get(&c, nm(5).c_str(), frame++, 0, 1, fake_load, fake_drop, &f);
        printf("cap 4, 6 names, the 6th held 600 frames: uploads during the hold old %llu, new %llu; images never freed old %llu, new live %zu\n",
               (unsigned long long)old_extra, (unsigned long long)(f.uploads - before), (unsigned long long)fo.uploads,
               f.live.size());
        CHECK(old_extra == 600, "the old cache should upload every frame: %llu", (unsigned long long)old_extra);
        CHECK(f.uploads - before == 0, "new: uploads while held %llu", (unsigned long long)(f.uploads - before));
        CHECK(f.live.size() <= 4, "new: live %zu", f.live.size());
        check_consistent(c, f);
    }
    // 2. Six names in turn for a long time (cap 4): entries and live images stay within the cap, loads only on re-entry
    {
        Fake f; IconCache c = {}; c.cap = 4;
        uint64_t frame = 1;
        for (int round = 0; round < 50; round++)
            for (int i = 0; i < 6; i++)
                for (int fr = 0; fr < 30; fr++) icon_cache_get(&c, nm(i).c_str(), frame++, 0, 1, fake_load, fake_drop, &f);
        printf("cap 4, 6 names x 50 rounds x 30 frames: loads %llu (one per name change: %d), live %zu, drops %llu\n",
               (unsigned long long)f.loads, 50 * 6, f.live.size(), (unsigned long long)f.drops);
        CHECK(f.loads == 50 * 6, "loads %llu", (unsigned long long)f.loads);
        CHECK(f.live.size() == 4, "live %zu", f.live.size());
        check_consistent(c, f);
    }
    // 3. More than 64 names at the full size: live images never past ICON_CACHE_MAX, the visible one kept
    {
        Fake f; IconCache c = {};
        uint64_t frame = 1;
        for (int i = 0; i < 200; i++)
            for (int fr = 0; fr < 3; fr++) {
                uint64_t a = icon_cache_get(&c, nm(i).c_str(), frame, 0, 1, fake_load, fake_drop, &f);
                uint64_t b = icon_cache_get(&c, nm(1000).c_str(), frame, 0, 1, fake_load, fake_drop, &f);  // (the bow, always there)
                CHECK(a && b, "a visible icon missing at frame %llu", (unsigned long long)frame);
                frame++;
            }
        printf("200 names (+1 kept): loads %llu, live %zu (max %d), evicted %llu\n", (unsigned long long)f.loads, f.live.size(),
               ICON_CACHE_MAX, (unsigned long long)c.st.evicted);
        CHECK(f.loads == 201, "loads %llu", (unsigned long long)f.loads);
        CHECK((int)f.live.size() <= ICON_CACHE_MAX, "live %zu", f.live.size());
        check_consistent(c, f);
    }
    // 4. Items drawn in the same frame are never evicted for each other: cap 2, three in one frame
    {
        Fake f; IconCache c = {}; c.cap = 2;
        uint64_t a = icon_cache_get(&c, "A", 7, 0, 1, fake_load, fake_drop, &f);
        uint64_t b = icon_cache_get(&c, "B", 7, 0, 1, fake_load, fake_drop, &f);
        uint64_t x = icon_cache_get(&c, "C", 7, 0, 1, fake_load, fake_drop, &f);
        CHECK(a && b && !x, "third in the same frame should get the fixed icon");
        CHECK(c.st.no_slot == 1 && f.loads == 2, "no_slot %llu loads %llu", (unsigned long long)c.st.no_slot, (unsigned long long)f.loads);
        uint64_t x2 = icon_cache_get(&c, "C", 8, 0, 1, fake_load, fake_drop, &f);  // (next frame: A or B may go)
        CHECK(x2, "next frame C loads");
        CHECK(icon_cache_get(&c, "A", 8, 0, 1, fake_load, fake_drop, &f) || icon_cache_get(&c, "B", 8, 0, 1, fake_load, fake_drop, &f),
              "one of A, B still there");
        check_consistent(c, f);
    }
    // 5. The same item on two buttons: one load
    {
        Fake f; IconCache c = {};
        for (uint64_t fr = 1; fr <= 600; fr++) {
            icon_cache_get(&c, "Weapon_Shield_030", fr, 0, 1, fake_load, fake_drop, &f);
            icon_cache_get(&c, "Weapon_Shield_030", fr, 0, 1, fake_load, fake_drop, &f);
        }
        CHECK(f.loads == 1, "loads %llu", (unsigned long long)f.loads);
    }
    // 6. Absent stays absent for the mount; a new mount loads again
    {
        Fake f; IconCache c = {}; f.absent.insert("Obj_Missing");
        for (uint64_t fr = 1; fr <= 600; fr++) icon_cache_get(&c, "Obj_Missing", fr, fr * 33, 1, fake_load, fake_drop, &f);
        CHECK(f.loads == 1, "absent: loads %llu", (unsigned long long)f.loads);
        icon_cache_get(&c, "Weapon_Sword_070", 601, 0, 1, fake_load, fake_drop, &f);
        size_t live = f.live.size();
        icon_cache_get(&c, "Obj_Missing", 602, 0, 2, fake_load, fake_drop, &f);  // (mounted again)
        CHECK(f.loads == 3 && c.st.invalidated == 1 && live == 1 && f.live.empty(), "new mount: loads %llu, live %zu",
              (unsigned long long)f.loads, f.live.size());
        check_consistent(c, f);
    }
    // 7. Not ready yet: tried again after 1 s, then backing off; once ready, kept
    {
        Fake f; IconCache c = {}; f.ready = false;
        uint64_t ms = 0, fr = 1;
        for (; ms < 3500; ms += 33) icon_cache_get(&c, "Weapon_Bow_036", fr++, ms, 1, fake_load, fake_drop, &f);
        CHECK(f.loads == 3, "not ready: loads in 3.5 s %llu (0, 1, 3 s)", (unsigned long long)f.loads);
        f.ready = true;
        for (; ms < 20000; ms += 33) icon_cache_get(&c, "Weapon_Bow_036", fr++, ms, 1, fake_load, fake_drop, &f);
        CHECK(f.uploads == 1 && f.loads == 4, "ready: uploads %llu loads %llu", (unsigned long long)f.uploads, (unsigned long long)f.loads);
        check_consistent(c, f);
    }
    // 8. The byte limit: 256-pixel icons, 1 MB for at most 4, the visible one kept
    {
        Fake f; IconCache c = {}; f.bytes = 256 * 256 * 4; c.max_bytes = 1 << 20;
        for (int i = 0; i < 10; i++) icon_cache_get(&c, nm(i).c_str(), 100 + i, 0, 1, fake_load, fake_drop, &f);
        CHECK(c.bytes <= c.max_bytes && f.live.size() == 4, "bytes %llu live %zu", (unsigned long long)c.bytes, f.live.size());
        check_consistent(c, f);
    }
    // 9. Back to the menu and a new game (a reboot: a new mount), everything dropped
    {
        Fake f; IconCache c = {};
        for (int i = 0; i < 10; i++) icon_cache_get(&c, nm(i).c_str(), 1 + i, 0, 1, fake_load, fake_drop, &f);
        icon_cache_get(&c, nm(0).c_str(), 50, 0, 2, fake_load, fake_drop, &f);
        CHECK(f.live.size() == 1 && f.drops == 10, "live %zu drops %llu", f.live.size(), (unsigned long long)f.drops);
        check_consistent(c, f);
    }
    printf(fails ? "test_icon_cache: %d FAILED\n" : "test_icon_cache: all passed\n", fails);
    return fails != 0;
}
