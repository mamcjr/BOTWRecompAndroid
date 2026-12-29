// Part of runtime/coop.c (included there, same translation unit): shared world progress, chests and items (P5, slice 1).
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage
// Wind Recomp contributors): runtime/coop/world.inc (flags, named list, quest list), gate.inc (named_seen, pouch_read,
// gdt_set_bool, acq_send, world_event EV_WORLD / EV_ITEM, give_shared_item, the pick-up panel, the chest lid, chest_early,
// chest_mine, world_frame) and enemies_frame.inc (world_flags). The other slices are their own files: shrine entrance / tower
// gate / cutscenes (coop_story.inc), switches and doors (coop_switches.inc), objects (coop_objects.inc), drops (coop_drops.inc),
// Divine Beasts (coop_beast.inc), the castle and Captured Memories (coop_castle.inc), trees (coop_trees.inc), fire
// (coop_fire.inc), water (coop_water.inc). The event dispatch below calls each of them.
//
// Rule: items are shared with a player who was close when they were got. The game records a chest opened / a placed item
// or weapon picked up as a bool game flag "<MainField|CDungeon|MainFieldDungeon>_<actor name>_<HashId>", and shrine /
// tower / quest progress as named flags (Clear_ / CompleteTreasure_DungeonNNN, MapTower_NN, Clear_Remains*, quest steps).
// We diff all bool flags 4 times a second; a flag that turns on and is one of those (names known from the placed actors
// around us, whose flag name we build and hash, and a fixed list) opens an "acquisition": the items that reach the pouch
// in the next seconds came with it. Then one reliable event names the flag (and where our player is: COOP_EV_WORLD) and
// one more per item (COOP_EV_ITEM). The other side, if its player is within the share radius of that spot in the same
// area, sets the flag (a picked item vanishes there too: its actor is deleted; a chest's lid opens and is locked), and
// gets the same items (the pick-up panel shows them). Farther away: nothing, except that a chest opened far away is
// still opened here (flag set, our copy locked), its items not given. Enemy loot is not shared this way.
// Only polling and guest calls (no function hooks): the same in Recompiled and Native mode.
// SAVAGEWIND_COOP_SHARE=0: off; _SHARE_RADIUS=<m> (default 40); _QUESTS=0: no quest step flags; LARECOMP_COOP_SHARELOG=1:
// a status line every 10 s. The reference's chest switches (SAVAGEWIND_COOP_CHESTOPEN, _CHESTEARLY, _CHESTBOTH,
// _CHESTFAR, _CHESTSHUT, _CHESTITEMEARLY, _CHESTPAUSE, _CHESTLIDNEAR, _SHRINEFLAGS, _KOROK, _KOROKCOUNT, _FULLDROP,
// _GETDEMO, _ORBWAIT: =0 turns each off) keep their names.
//
// Game side (1.9.0): gdt manager *(0x7001e3b188), read-buffer TriggerParam *(mgr+0xc00), its bool flags {u32 count, u32 cap,
// Flag **} at +0x08, a flag's value is bit 0 of +0xb and its name's crc32 (zlib's, as crc32_text) at +0xc; setBool helper
// 0x7000bc162c(mgr + 0xbb0, bool, SafeString *name, 1, 1). Pouch: *(0x7001e18570), item list (OffsetList) at +0x68,
// item = node - 8, +0x18 type, +0x20 value, name char* +0x30; add 0x7000e81250(SafeString *name, int count).
// Sessions (coop_session.h: a guest playing in the host's world): a world flag is everybody's, wherever they are - the
// host takes the flags of guests too far away to share, and sends all that turn on to them (the flag only, no items).
#include "coop_session.h"
#include "cheats.h"  // (FOUNDRUPEES: the "Rupees don't run out" cheat's gains are not found rupees)
#define A_GDT_MGR 0x7001e3b188ull
#define A_GDT_SET_BOOL_EX 0x7000bc162cull
#define A_GDT_SET_S32_EX 0x7000d3b46cull
#define GDT_S32_VALUE 0x18  // (the reference's: +0x18 value, +0x1c name crc32; s32 flags: count +0x18, ptrs +0x20)
#define A_PICKUP_WIN 0x7000e7aee0ull  // (SafeString *name): the small "got item" panel on the left
#define A_SCREEN_MGR 0x7001e374b8ull
#define EV_WORLD COOP_EV_WORLD
#define EV_ITEM COOP_EV_ITEM
#define FLAG_MAX 65536
#define NAMED_MAX 2048
#define POUCH_MAX 512
#define ACQ_ITEMS 8
#define ACQ_WAIT_NS 6000000000ull    // items may come seconds after the flag (a chest's opening scene)
#define ACQ_SETTLE_NS 1000000000ull  // after the last item: send
#define SHARE_SETTLE_NS 3000000000ull  // the world must have been up this long before actors are touched
typedef CoopEvWorld EvWorld;
typedef CoopEvItem EvItem;
_Static_assert(sizeof(EvWorld) <= COOP_EVENT_DATA && sizeof(EvItem) <= COOP_EVENT_DATA, "event sizes");
_Static_assert(sizeof(EvWorld) == 116 && sizeof(EvItem) == 68, "wire format of EV_WORLD / EV_ITEM (the reference's)");
static struct Named { uint32_t crc, hashid; uint64_t seen_ns; char name[96]; } named[NAMED_MAX];
static int named_n;
static uint8_t flag_val[FLAG_MAX];
static int flag_n;  // 0: no baseline (a load, an area change)
struct PouchCount { char name[64]; int32_t count; };
static struct PouchCount pouch_prev[POUCH_MAX];
static int pouch_prev_n = -1;  // -1: no baseline
static struct {
    bool open;
    uint64_t opened_ns, last_item_ns;
    EvWorld w;
    EvItem items[ACQ_ITEMS];
    int n;
    bool early;  // (chest_mine: our chest's items, sent as soon as they reached the pouch)
    int32_t rupees;    // (FOUNDRUPEES) what our wallet gained with it (a chest's rupee, a quest's pay)
    bool rupee_seen;   // (FOUNDRUPEES) its first wallet look done
    int32_t keys;      // (SMALLKEY) the small keys our map's count gained with it
} acq;
// (Savage Wind Co-op 0.6.7 FOUNDRUPEES, GitHub #131 there; 0.6.9 SMALLKEY, #31 there; reference runtime/coop/gate.inc) A
// chest's rupees and a quest's pay go to the wallet, not the pouch, and a shrine / Divine Beast chest's small key to the
// map's key counter: neither was seen by the pouch diff, so a partner got an empty chest (and could not open their own
// copy either). Both are diffed like the pouch while an acquisition is open and sent after its items as EV_ITEM
// COOP_ITEM_RUPEES (parts of at most 999) / COOP_ITEM_SMALLKEY; the receiver adds them to its wallet / key count.
// SAVAGEWIND_COOP_FOUNDRUPEES=0, _SMALLKEY=0: off (each side).
static int32_t rupee_prev = -1;      // our wallet at the last look (-1: no baseline)
static int32_t rupee_buf_base = -1;  // (a gain just before a flag: the wallet before it)
static uint64_t rupee_buf_ns;
static int32_t keys_prev = -1;       // our map's small keys at the last look (-1: no baseline)
static int32_t keys_pend;            // a partner's small keys we added that the count does not show yet
static uint64_t keys_pend_ns;        // (when the last of them was added)
// (chest_mine) the chest flag whose items went out at the pick-up: its own turning on later sends nothing
static uint32_t chest_early_sent_crc;
static uint64_t chest_early_sent_ns;
static struct { uint32_t crc; uint64_t at_ns; } applied[64];  // flags we set for the peer (not ours to send back)
static int applied_next;
static struct {  // per sender
    bool taken;  // its last EV_WORLD was taken here (its EV_ITEMs follow it)
    bool chest;  // ... and it was a chest (its EV_ITEMs get the pick-up panel)
    int items;   // EV_ITEMs taken since (at most ACQ_ITEMS, what a sender sends)
} peer_w[COOP_MAX_PLAYERS];
static uint64_t world_mem;     // guest scratch: SafeString + text (reset on reboot)
static uint64_t share_world_since;  // when the world came up (0: loading); nothing is touched in the first 3 s
static uint64_t local_chest_open_ns;  // when our Link last played the chest-opening AS (GetTreasurebox_Unlock / _Kick)
static Cpu *share_c;           // for the scans' callbacks (walk_actors passes none)
static float share_me[3];

static bool share_on(void) {
    static int on = -1;
    if (on < 0) on = !(getenv("SAVAGEWIND_COOP_SHARE") && !strcmp(getenv("SAVAGEWIND_COOP_SHARE"), "0"));
    return on;
}
static bool share_sw(const char *env) {  // (the reference's look_on / env_on: on unless "=0")
    const char *e = getenv(env);
    return !(e && !strcmp(e, "0"));
}
static float share_radius(void) {
    static float r = -1;
    if (r < 0) {
        const char *s = getenv("SAVAGEWIND_COOP_SHARE_RADIUS");
        r = s && atof(s) > 0 ? (float)atof(s) : 40.0f;
    }
    return r;
}
static bool quests_on(void) {
    static int on = -1;
    if (on < 0) on = !(getenv("SAVAGEWIND_COOP_QUESTS") && !strcmp(getenv("SAVAGEWIND_COOP_QUESTS"), "0"));
    return on;
}
static bool korok_on(void) {
    static int on = -1;
    if (on < 0) on = !(getenv("SAVAGEWIND_COOP_KOROK") && getenv("SAVAGEWIND_COOP_KOROK")[0] == '0');
    return on;
}
static uint32_t crc_of(const char *s) { return crc32_text(s); }  // (zlib's crc32, which the game's flag names use too)
static bool share_in_world(void) { return share_world_since && plat_now_ns() - share_world_since > SHARE_SETTLE_NS; }

// The area's text (what local_area() hashes): "MainField", else "<type>/<name>" ("CDungeon/Dungeon126")
static uint32_t share_area(char *out, size_t cap) {
    uint64_t t = LD64(G(A_MAP_TYPE) + 8), n = LD64(G(A_MAP_NAME) + 8);
    const char *type = in_window(t) ? (const char *)(uintptr_t)t : "", *name = in_window(n) ? (const char *)(uintptr_t)n : "";
    char text[96];
    if (!strcmp(type, "MainField")) snprintf(text, sizeof text, "%s", type);
    else snprintf(text, sizeof text, "%.40s/%.40s", type, name);
    if (out) snprintf(out, cap, "%s", text);
    return crc32_text(text);
}

static bool share_paused(void) { return framepace_in_menu(); }  // (a menu / pause screen: the game's clock stands)

static void named_add(const char *name, uint32_t hashid, uint64_t now) {
    uint32_t crc = crc_of(name);
    int k = 0;
    while (k < named_n && named[k].crc != crc) k++;
    if (k == named_n) {
        if (named_n < NAMED_MAX) named_n++;
        else {  // full: replace the longest unseen
            k = 0;
            for (int i = 1; i < named_n; i++) if (named[i].seen_ns < named[k].seen_ns) k = i;
        }
        named[k].crc = crc, named[k].hashid = hashid;
        snprintf(named[k].name, sizeof named[k].name, "%s", name);
    }
    named[k].seen_ns = now;
}

// The fixed progress flags: shrines, towers, Divine Beasts, and quests (seen_ns UINT64_MAX: never replaced). Not the
// shrines' Open_DungeonNNN (they go with the shrine entrance, a later slice) nor Enter_/Access_/Die_ of the Divine Beasts.
static void named_story(void) {
    static const char *const kinds[] = {"Clear_Dungeon", "CompleteTreasure_Dungeon"};
    static const char *const beasts[] = {"Clear_RemainsWind", "Clear_RemainsWater", "Clear_RemainsFire",
                                         "Clear_RemainsElectric"};
    static const char *const quest_deps[] = {
        "AncientLabo_AncientAssistant001_SSLv2Get", "BloodyMoonReliefFirstTime", "Boko_Away", "CourageFirstDemoKill",
        "Demo004_0", "Demo004_0_1st", "Demo164_0", "Demo166_0", "Dungeon_Clear_1", "Dungeon_Clear_4",
        "Enemy_Dragon_Electric_DoorOpen", "Enemy_Dragon_Fire_DoorOpen", "Enemy_Dragon_Ice_DoorOpen",
        "Enemy_Dragon_Ice_DropItem", "Guide_Scope", "IsGet_Obj_Camera", "IsGet_Obj_SheikSensor", "IsGet_PlayerStole2",
        "IsGet_PlayerStole2_Vagrant", "IsPlayed_Demo004_0", "IsPlayed_Demo104_0", "IsPlayed_Demo164_0",
        "IsPlayed_Demo166_0", "IsPlayed_Demo318_0", "IsStart_Obj_SheikSensor", "Kakariko001_GaveChampionShirt",
        "MapTower_02_Info", "MapTower_07_Demo", "MapTower_DemoFirst", "MiniMapSensor_Demo", "NPC_Goron017_Golem",
        "NPC_Goron023_Go", "Npc_HatenoSee00_Get",
        "Npc_King_Parasail002_Appear", "Npc_King_Parasail004_Appear", "Npc_Zora005_Go", "Npc_oasis050_Go",
        "Open_StartPoint", "PowerFirstDemoKill", "RemainsElectric_2nd", "RevivalGreatFairy3",
        "Rito_NPC010p_Go_UMiiVillage", "Water_Relic_ArmorSend", "WisdomFirstDemoKill",
    };
    static const char *const quest_steps[] = {
        "100enemy:Ready,Activated,Finish,ToDeku,Active,Active2,Active3", "Animal_Forest:Ready,Activated,Finish",
        "BalladOfHeroGerudo:Ready,Activated,Finish,Seek1stDungeon,Seek2ndDungeon,Seek3rdDungeon,ToRemains",
        "BalladOfHeroGoron:Ready,Activated,Finish,Seek1stDungeon,Seek3rdDungeon,Seek2ndDungeon,ToRemains",
        "BalladOfHeroRito:Ready,Activated,Finish,Seek1stDungeon,Seek2ndDungeon,Seek3rdDungeon,ToRemains",
        "BalladOfHeroZora:Ready,Activated,Finish,Seek1stDungeon,Seek2ndDungeon,Seek3rdDungeon,ToRemains",
        "BalladOfHeroes:Ready,Activated,Finish,Step01,Retire,Retire_Dungeon04,Step02,Step02_Dungeon01,Step02_Dungeon02,Step02_Dungeon03,Step2_Dungeon4,Step03,Step04,Step05,Step06",
        "BloodyMoonRelief:Ready,Activated,Finish", "Bottle_Mes:Ready,Activated,Finish,Step10,Step30",
        "Carnivorous_Boy:Ready,Activated,Finish",
        "CarryingBlueFireEXMini:Ready,Activated,Finish,Permit,Carry,Fired,Camera,Repaired",
        "Cliff_Maze:Ready,Activated,Finish", "CompleteDungeon:Ready,Activated,Finish",
        "CursedStatue:Ready,Activated,Finish,Game", "DarkWoods:Ready,Activated,Finish",
        "Desert_Maze:Ready,Activated,Finish", "DokuroEye:Ready,Activated,Finish",
        "DontDamageFlower:Ready,Activated,Finish", "Drag_Hero:Ready,Activated,Finish,Step1",
        "Electric_Relic:Ready,Activated,Finished,Defeat,GetBack,Search,Arrival,Deliver,Strategy,Invasion",
        "FairyFountain:Ready,Activated,Finish", "FindDungeon:Ready,Activated,Finish,1stClear,AllClear",
        "Find_4Relic:Ready,Activated,Finish,1stClear,2ndClear,3rdClear,4thClear", "Find_Impa:Ready,Activated,Finish",
        "Fire_Relic:Ready,Activated,Finished,Dungeon,NorthMine,Storage,GoGoronCity,GoDeathMt,Bridge,Battle,BattlePlaying",
        "FironeMini_GiantHorse:Ready,Activated,Finish",
        "FironeMini_HeartPond:Ready,Activated,Finish,GetFlower,PresentFlower",
        "FironeMini_HorseEnemy:Ready,Activated,Finish,Exterminate",
        "FironeMini_TerribleThunder:Ready,Activated,Finish,Remove", "FirstOhenro:Ready,Activated,Finish,Step2",
        "FirstTower:Ready,Activated,Finish", "FourJewel:Ready,Activated,Finish",
        "Gaman:Ready,Activated,Finish,Step1,Step1_2,Step1_2_1,Step1_2_2,Step1_2_3,Step1_2_4,Step1_2_5,Step1_2_6,Step1_2_7,Step1_2_8,Step1_2_9,Step1_2_10,Step1_2_11,Step1_2_12,Step1_2_13,Step1_2_Failed,Step1_2_Successed,Step2,Gaman_Step2_2,Step2_3,Step2_4,Step2_5,Step2_6,Step2_7,Step2_8,Step2_9,Step2_10,Step2_11,Step2_12,Step2_13,Step2_14,Step2_15,Step2_16,Step2_17,Step2_18,Step2_19,Step2_20,Step2_21,Gaman_Step2_Failed",
        "GanonQuest:Ready,Activated,Finished", "GerudoMiniJewel:Ready,Activated,Finished",
        "Gerudo_CarryIce:Ready,Activated,Finished,Gerudo_CarryIce_bar,Get,Delivered", "Gerudo_CarryIce_mini:Ready",
        "Gerudo_Ch_FindingValetta:Ready,Activated,Finish,Step1,Step2", "Gerudo_Ch_Helmet:Ready,Activated,Finish",
        "Gerudo_Ch_Poison:Ready,Activated,Finish,Step1,Step2", "Gerudo_Ch_SandWarm:Ready,Activated,Finish",
        "Gerudo_Ch_SecretClub:Ready,Activated,Finish", "Gerudo_Ch_SnowBoots:Ready,Activated,Finish",
        "Gerudo_Ch_SnowMT:Ready,Activated,Finish", "Gerudo_HorseBuyer:Ready,Activated,Finish",
        "Gerudo_tsukamidake:Ready,Activated,Finish", "Get_MasterSword:Ready,Activated,Finish",
        "Giant_ZoraMini:Ready,Activated,Finish,Step1", "GodTree:Ready,Activated,Finish",
        "GoronCamp:Ready,Activated,Finish,GameReady,ResetGame",
        "GoronCamp_mini:Ready,Activated,Finish,GameReady,ResetGame",
        "GoronCityMini_BeatGolem:Ready,Activated,Finish,Beated", "GoronMini_ImportGem:Ready,Activated,Finish",
        "GoronMini_WallCrackTBox:Ready,Activated,Finish,GetOn,Get",
        "GoronsRock:Ready,Activated,Finish,Step005,Step010,Step020,Step030,Step040",
        "GotoZoraVillage:Ready,Activated,Finish,Step1", "HateeluMini_Treasure:Ready,Activated,Finish",
        "HatenoMini_BlueFire:Ready,Activated,Finish,Meet,Carry", "HatenoMini_CameraBoy:Ready,Activated,Finish,Shot",
        "HatenoMini_DevilSeal:Ready,Activated,Finish,GiveUtsuwa",
        "HatenoMini_GoatThief:Ready,Activated,Finished,Extermination",
        "HatenoMini_LoveInsects:Ready,Activated,Finish,Answer,Report",
        "HatenoMini_MyHome:Ready,Activated,Finish,Wood,Repurchase,Furniture",
        "HatenoMini_ThreeTree:Ready,Activated,Finished",
        "HatenoMini_WeaponMania:Ready,Activated,Finish,Weapon01,Weapon02,Weapon03,Weapon04,Weapon05,Weapon06,Weapon07",
        "HatenoMini_WhiteDragon:Ready,Activated,Finish,Step1,Play",
        "Hateno_SheikPad_PowerUp:Ready,Activated,Finish,Explain", "HigakkareMini_RedDragon:Ready,Activated,Finish,Step1",
        "HigakkareMini_StrangeMan:Ready,Activated,Finish", "HutagoHatago_Ch_001:Ready,Activated,Finish",
        "HyruleDepthMini_WhiteHorse:Ready,Activated,Finish", "HyrulePlainMini_Balloon:Ready,Activated,Finish",
        "Kakariko_Ch_004:Ready,Activated,Finish", "Kakariko_Ch_005:Ready,Activated,Finish",
        "Kakariko_Ch_006:Ready,Activated,Finish,Light", "Kakariko_Ch_Cooking2:Ready,Activated,Finish",
        "Kakariko_Ch_Cooking3:Ready,Activated,Finish", "Kakariko_Ch_Cooking4:Ready,Activated,Finish",
        "Kakariko_Cha_001:Ready,Activated,Finish", "Kakariko_Cha_003:Ready,Activated,Finish,10kokko",
        "Kaka_Kokko:01,02,03,04,05,06,07,08,09,10",  // (2026-11-21) cuccos back in the pen, one per bird
        "KnightDoll:Ready,Activated,Finish", "KorokMini_KorokShiren:Ready,Activated,Finish,Step010",
        "KorokMini_RiddleShiren:Ready,Activated,Finish,Step010,Step020,Step030,Step040",
        "KorokMini_RodShiren:Ready,Activated,Finish", "KorokMini_UMAShiren:Ready,Activated,Finish",
        "MacuseIseki:Ready,Activated,Finish", "MagneticFld:Ready,Activated,Finish",
        "MarittaMini_BigWhales:Ready,Activated,Finish",
        "MinakkareMini_Dragonfly:Ready,Activated,Finish,LittleSister,Dragonfly,Through,Give",
        "MinamihateeluMini_touzoku:Ready,Activated,Finish,FindTreasure", "MiniGame100enemy:Ready",
        "MiniGame_HorseRace:Ready", "MiniGame_KitakkareBF:1stClear", "MiniGame_ParasailArchery:Ready,Activated,Playing",
        "MouthofDragon:Ready,Activated,Finish,Step1", "MtMotelMini_Landscape:Ready,Activated,Finished",
        "My_Hero:Ready,Activated,Finish", "NakedIsland:Ready,Activated,Finish",
        "Oasis_Drug_Challenge:Ready,Activated,Finish", "OldKorok_Help:Ready,Activated,Finish,Maracus",
        "OneHundred:Ready,Activated,Finish,Step1", "PictureMemory:Ready,Activated,Finish,GetShirt,First1,Find11,Last1",
        "Relief_Landing:Ready,Activated,Finish", "Remains_Fancier:Ready,Activated,Finish,Step1",
        "RinelSearch:Ready,Activated,Finish", "RitoMini_Cook:Ready,Activated,Finish",
        "RitoMini_Flint:Ready,Activated,Finish", "RitoMini_IceGolem:Ready,Activated,Finish,Beated",
        "RitoRabitMountain:Ready,Activated,Finish", "RitoSongMystery:Ready,Activated,Finished,Shrine,Sister",
        "RitoUmayadoMini_HotRecipe:Ready,Activated,Finish",
        "Rito_BrosRock:Ready,Activated,Finish,Rito_BrosRock_Step1,Rito_BrosRock_Step2",
        "Rito_KeelSearch:Ready,Activated,Finish,Step1", "RiversideMini_CastleWeapon:Ready,Activated,Finish",
        "RiversideMini_RoyalRecipe:Ready,Activated,Finish", "SandStorm:Ready,Activated,Finish",
        "SanrokuMini_Lizard:Ready,Activated,Finish", "SearchStone:Ready,Activated,Finish,Step1",
        "SecretofObject:Ready,Activated,Finish", "SeekerEye:Ready,Activated,Finish",
        "SetugenUmayadoMini_Umahonephoto:Ready,Activated,Finish", "Shadow_Sign:Ready,Activated,Finish",
        "ShieldofKolog:Ready,Activated,Finish,Step010,Retire", "ShieldofKolog_mini:Ready,Activated,Finish,Retire,Goal",
        "Solitary_Maze:Ready,Activated,Finish", "StatueofZora:Ready,Activated,Finish,Step1",
        "StolenBook:Ready,Activated,Finish", "SunazarashiRace:Ready,Activated,Finish,Step1,Step2,Step3",
        "SunazarashiRace_mini:Ready", "TabantaBridgeMini_Sundial:Ready,Activated,Finish,Play",
        "Threebros_giant:Ready,Activated,Finish", "Thunder_Sword:Ready,Activated,Finish,Step010",
        "TreasureHunt01:Ready,Activated,Finish,Step01", "TreasureHunt02:Ready,Activated,Finish,Step01",
        "TreasureHunt03:Ready,Activated,Finish,Step01", "TreasureHunt04:Ready,Activated,Finish,Step01",
        "TreasureHunt_touzoku01:Ready,Activated,Finish,Step01", "TreasureHunt_touzoku02:Ready,Activated,Finish,Step01",
        "TreasureHunt_touzoku03:Ready,Activated,Finish,Step01", "TreasureHunt_touzoku04:Ready,Activated,Finish,Step01",
        "TreasureHunt_touzoku05:Ready,Activated,Finish,Step01", "TreasureHunt_touzoku06:Ready,Activated,Finish,Step01",
        "TreasureHunt_touzoku07:Ready,Activated,Finish,Step01", "TreasureHunt_touzoku08:Ready,Activated,Finish,Step01",
        "TutorialDungeon:Ready,Finish", "TwoWheels:Ready,Activated,Finish",
        "UMiiMini_GiveCake:Ready,Activated,Finish,Give",
        "UMiiMini_MakeVillage:Ready,Activated,Finish,Invite01,Invite02,Invite03,Invite04,Wood01,LookFor01,Wood02,LookFor02,Wood03,LookFor03,Wood04,LookFor04,LookFor05,Invite05,Marry",
        "UMiiMini_RichmansHobby:Ready,Activated,Finish", "UotoriMini_RecipeSea:Ready,Activated,Finish",
        "UotoriMini_RecoverBay:Ready,Activated,Finish,Exterminate",
        "UotoriMini_SinkTreasure:Ready,Activated,Finish,Salvage",
        "Water_Relic:Ready,Activated,Finished,Step5,Step1,Step1_1,Step1_2,Step2,Step3,Step4",
        "Wind_Relic:Ready,Activated,Finished,Dungeon,Saki,Step1,Parashawl,ParashawlPlaying,ParashawlFinished,Battle,BattlePlaying,BattleFinished",
        "ZoraMini_DiveChallenge:Ready,Activated,Finish,Step1,Step2", "ZoraMini_FlowedWife:Ready,Activated,Finish",
        "ZoraMini_HarvestingStone:Ready,Activated,Finish", "ZoraMini_ReliefSearch:Ready,Activated,Finish,SearchRelief",
        "Zora_FlogMini:Ready,Activated,Finish", "bf2_collabo:Ready,Activated,Finish",
        "isso_treasure_mini:Ready,Activated,Finish,open,Step2",
    };
    char s[96];
    for (int d = 0; d <= COOP_SHRINE_MAX; d++)
        for (size_t k = 0; k < sizeof kinds / sizeof *kinds; k++)
            snprintf(s, sizeof s, "%s%03d", kinds[k], d), named_add(s, 0, UINT64_MAX);
    for (int t = 1; t <= 15; t++) {
        snprintf(s, sizeof s, "MapTower_%02d", t), named_add(s, 0, UINT64_MAX);
        snprintf(s, sizeof s, "Location_MapTower%02d", t), named_add(s, 0, UINT64_MAX);
    }
    for (int b = 0; b < 4; b++) named_add(beasts[b], 0, UINT64_MAX);
    {   // (Savage Wind Co-op 0.6.4's beast catch-up, coop_beast.inc: all terminals on. Appear_PGanon<Beast>, the boss
        // fight, is not sent live, as in 0.6.4: only the catch-up sends it; share_flag_ok takes it.)
        static const char *const bn[] = {"Water", "Fire", "Wind", "Electric"};
        for (int b = 0; b < 4; b++) snprintf(s, sizeof s, "Access_AllTerminal%s", bn[b]), named_add(s, 0, UINT64_MAX);
    }
    castle_named(), memories_named();
    for (size_t i = 0; i < sizeof quest_deps / sizeof *quest_deps; i++) named_add(quest_deps[i], 0, UINT64_MAX);
    if (!quests_on()) return;
    for (size_t i = 0; i < sizeof quest_steps / sizeof *quest_steps; i++) {
        const char *q = quest_steps[i], *colon = strchr(q, ':');
        if (!colon) continue;
        int qlen = (int)(colon - q);
        const char *p = colon + 1;
        while (*p) {
            const char *comma = strchr(p, ',');
            int slen = comma ? (int)(comma - p) : (int)strlen(p);
            snprintf(s, sizeof s, "%.*s_%.*s", qlen, q, slen, p);
            named_add(s, 0, UINT64_MAX);
            p += slen + (comma ? 1 : 0);
        }
    }
}

static bool share_actor_name(const char *n) {
    return !strncmp(n, "TBox_", 5) || !strncmp(n, "Item_", 5) || !strncmp(n, "Weapon_", 7) || !strncmp(n, "Armor_", 6);
}
static bool chest_name(const char *n) { return !strncmp(n, "TBox_", 5); }
// (Korok puzzles and seeds: every hidden Korok has a saved bool "MainField_<actor>_<HashId>"; the Korok actor exists once
// its puzzle is solved, so its flag name is learned when it appears near us and goes out like a picked item)
static bool korok_actor_name(const char *n) { return !strncmp(n, "Npc_HiddenKorok", 15) && korok_on(); }
static int share_want(const char *n) { return share_actor_name(n) || korok_actor_name(n) ? 0 : -1; }
static int share_want_chest(const char *n) { return chest_name(n) ? 0 : -1; }
static int share_want_placed(const char *n) { return share_actor_name(n) ? 0 : -1; }

static float share_f32(uint64_t a) { return *(const float *)(uintptr_t)a; }
static void share_walk(int (*want)(const char *), void (*fn)(uint64_t, const char *)) {
    uint64_t pinfo = LD64(G(A_PLAYER_INFO));
    if (in_window(pinfo)) walk_actors(share_c, LD64(pinfo + PINFO_PLAYER), want, fn);
}

// ---- the placed things around us, by flag name
static const char *named_prefix;
static uint64_t named_now;
static void named_seen(uint64_t a, const char *name) {
    float p[3];
    if (enemy_dist(a, share_me, p) > 60.0f || castle_flag_private(name)) return;
    uint32_t hid = actor_hash(share_c, a);
    if (!hid) return;
    char flag[96];
    snprintf(flag, sizeof flag, "%s_%s_%u", named_prefix, name, hid);
    named_add(flag, hid, named_now);
}

// ---- the game's pouch and flags
static int pouch_read(struct PouchCount *out) {
    uint64_t mgr = LD64(G(A_POUCH_MGR));
    if (!in_window(mgr)) return -1;
    uint64_t head = mgr + 0x68, node = LD64(head + 8);
    int n = 0;
    for (int step = 0; step < 1000 && in_window(node) && node != head; step++, node = LD64(node + 8)) {
        uint64_t item = node - 8, np = LD64(item + 0x30);
        if (!in_window(np)) continue;
        int32_t type = (int32_t)LD32(item + 0x18), value = (int32_t)LD32(item + 0x20);
        // Weapons, bows, shields, armor: one entry each (value is durability). Arrows, materials, food, key items:
        // the value is the count.
        int32_t count = (type == 2 || type >= 7) ? value : 1;
        char name[64];
        snprintf(name, sizeof name, "%.63s", (const char *)(uintptr_t)np);
        int k = 0;
        while (k < n && strcmp(out[k].name, name)) k++;
        if (k == n) {
            if (n == POUCH_MAX) continue;
            snprintf(out[n].name, sizeof out[n].name, "%s", name), out[n].count = 0, n++;
        }
        out[k].count += count;
    }
    return n;
}

static int32_t pouch_count_of(const char *name) {  // (as pouch_read counts it; -1: no pouch)
    static struct PouchCount all[POUCH_MAX];
    int n = pouch_read(all);
    if (n < 0) return -1;
    for (int i = 0; i < n; i++)
        if (!strcmp(all[i].name, name)) return all[i].count;
    return 0;
}

static uint64_t world_safestring(const char *text) {
    if (!world_mem) world_mem = (uint64_t)(uintptr_t)hle_alloc(0x100);
    if (!world_mem || strlen(text) >= 0xe0) return 0;
    ST64(world_mem, LD64(G(A_SAFESTRING_VT_SLOT)) + 0x10);
    ST64(world_mem + 8, world_mem + 0x10);
    memcpy((void *)(uintptr_t)(world_mem + 0x10), text, strlen(text) + 1);
    return world_mem;
}

// A bool flag's value by name (-1: no such flag)
static int gdt_get_bool(const char *name) {
    uint64_t mgr = LD64(G(A_GDT_MGR)), tp = in_window(mgr) ? LD64(mgr + 0xc00) : 0;
    if (!in_window(tp)) return -1;
    uint32_t count = LD32(tp + 0x08), crc = crc_of(name);
    uint64_t ptrs = LD64(tp + 0x10);
    static uint32_t hint[512];  // (the list is long and pointer-chased: where the flag was found last)
    uint32_t *h = &hint[crc & 511];
    if (*h < count && *h < FLAG_MAX && in_window(ptrs)) {
        uint64_t f = LD64(ptrs + 8ull * *h);
        if (in_window(f) && LD32(f + 0xc) == crc) return LD8(f + 0xb) & 1;
    }
    for (uint32_t i = 0; i < count && i < FLAG_MAX && in_window(ptrs); i++) {
        uint64_t f = LD64(ptrs + 8ull * i);
        if (in_window(f) && LD32(f + 0xc) == crc) return *h = i, LD8(f + 0xb) & 1;
    }
    return -1;
}
static bool gdt_get_s32(const char *name, int32_t *out) {
    uint64_t mgr = LD64(G(A_GDT_MGR)), tp = in_window(mgr) ? LD64(mgr + 0xc00) : 0;
    if (!in_window(tp)) return false;
    uint32_t count = LD32(tp + 0x18), crc = crc_of(name);
    uint64_t ptrs = LD64(tp + 0x20);
    static uint32_t hint[64];
    uint32_t *h = &hint[crc & 63];
    if (*h < count && *h < 20000 && in_window(ptrs)) {
        uint64_t f = LD64(ptrs + 8ull * *h);
        if (in_window(f) && LD32(f + 0x1c) == crc) return *out = (int32_t)LD32(f + GDT_S32_VALUE), true;
    }
    for (uint32_t i = 0; i < count && i < 20000 && in_window(ptrs); i++) {
        uint64_t f = LD64(ptrs + 8ull * i);
        if (in_window(f) && LD32(f + 0x1c) == crc) return *h = i, *out = (int32_t)LD32(f + GDT_S32_VALUE), true;
    }
    return false;
}
// GameDataMgr::setBool / setS32 internal helpers with bypass_perm = 1 on mgr + 0xbb0, so flags with IsProgramWritable =
// False (MapTower_01..15 and all quest step flags) are written too without setting IsChangedByDebug.
static bool gdt_set_ex(Cpu *c, uint64_t fn, const char *name, uint64_t val) {
    uint64_t mgr = LD64(G(A_GDT_MGR)), s = world_safestring(name);
    if (!in_window(mgr) || !s) return false;
    Cpu saved = *c;
    c->x[0] = mgr + 0xbb0, c->x[1] = val, c->x[2] = s, c->x[3] = 1, c->x[4] = 1;
    guest_call(c, G(fn));
    bool ok = (c->x[0] & 1) != 0;
    *c = saved;
    return ok;
}
static bool gdt_set_bool(Cpu *c, const char *name, bool val) { return gdt_set_ex(c, A_GDT_SET_BOOL_EX, name, val ? 1 : 0); }
static bool gdt_set_s32(Cpu *c, const char *name, int32_t val) {
    return gdt_set_ex(c, A_GDT_SET_S32_EX, name, (uint64_t)(uint32_t)val);
}

// (FOUNDRUPEES) Our wallet: the game flag CurrentRupee, set through the game's own s32 setter (so a save keeps it: the
// reference's RUPEESAVE, 0.6.9.1). The read buffer shows a set a frame later, so the caller counts what it set as given.
// With "Rupees don't run out" on, the cheat puts spent rupees back: such a gain is not found rupees, so none are counted.
static bool foundrupees_on(void) { return share_sw("SAVAGEWIND_COOP_FOUNDRUPEES"); }
static bool wallet_now(int32_t *out) {
    return foundrupees_on() && !rt_cheat_on(CHEAT_RUPEES) && gdt_get_s32(COOP_ITEM_RUPEES, out) && *out >= 0 && *out <= 999999;
}
// (SMALLKEY) the game's own key counter of the current map (0x70012082f8: its name; 0x7000d39620 get(name, 0); 0x7000d39960
// add(name, delta, 0): +1 when a key is picked up, -1 when a KeyLockedShutter takes one). Only in a shrine or a beast.
#define A_MAP_NAME_NOW 0x70012082f8ull
#define A_SMALLKEY_GET 0x7000d39620ull
#define A_SMALLKEY_ADD 0x7000d39960ull
static bool smallkey_call(Cpu *c, int32_t delta, int32_t *out) {  // (out: the count; else: add delta)
    char area[96];
    share_area(area, sizeof area);
    if (!share_sw("SAVAGEWIND_COOP_SMALLKEY") || (strncmp(area, "CDungeon/", 9) && strncmp(area, "MainFieldDungeon/Remains", 24)))
        return false;
    Cpu saved = *c;
    guest_call(c, G(A_MAP_NAME_NOW));
    uint64_t name = c->x[0];
    bool ok = in_window(name + 16) && in_window(LD64(name + 8));
    if (ok && out) {
        c->x[0] = name, c->x[1] = 0;
        guest_call(c, G(A_SMALLKEY_GET));
        *out = (int32_t)c->x[0];
        ok = *out >= 0 && *out < 1000;
    } else if (ok) {
        c->x[0] = name, c->x[1] = (uint64_t)(uint32_t)delta, c->x[2] = 0;
        guest_call(c, G(A_SMALLKEY_ADD));
    }
    *c = saved;
    return ok;
}

static void acq_send(void) {
    if (!acq.open) return;
    acq.open = false;
    bool ok = coop_net_send_event(EV_WORLD, &acq.w, sizeof acq.w);
    for (int i = 0; i < acq.n && ok; i++) ok = coop_net_send_event(EV_ITEM, &acq.items[i], sizeof acq.items[i]);
    char list[256] = "";
    for (int i = 0; i < acq.n; i++)
        snprintf(list + strlen(list), sizeof list - strlen(list), " %s x%d", acq.items[i].name, acq.items[i].count);
    for (int32_t left = acq.rupees; left > 0 && ok; left -= 999) {  // (FOUNDRUPEES: the receiver takes at most 999 an item)
        EvItem r = {left > 999 ? 999 : left, COOP_ITEM_RUPEES};
        ok = coop_net_send_event(EV_ITEM, &r, sizeof r);
    }
    if (acq.rupees > 0) snprintf(list + strlen(list), sizeof list - strlen(list), " rupees x%d", (int)acq.rupees);
    if (acq.keys > 0 && ok) {  // (SMALLKEY)
        EvItem k = {acq.keys > 9 ? 9 : acq.keys, COOP_ITEM_SMALLKEY};
        ok = coop_net_send_event(EV_ITEM, &k, sizeof k);
        snprintf(list + strlen(list), sizeof list - strlen(list), " small keys x%d", (int)acq.keys);
    }
    LOG("[coop] share: %s at %.1f %.1f %.1f, items:%s%s\n", acq.w.flag, acq.w.pos[0], acq.w.pos[1], acq.w.pos[2],
        list[0] ? list : " none", ok ? "" : " (NOT sent: no peer or queue full)");
    coop_session_world_flag(&acq.w, 0);  // (after it: the items of those nearby go first)
}

static bool share_despawn(Cpu *c, uint64_t actor) {  // (the game's own removal: false if it was already gone)
    if (!actor) return false;
    Cpu saved = *c;
    c->x[0] = actor, c->x[1] = 0;
    guest_call(c, G(A_DELETE_ACTOR));
    bool ok = (c->x[0] & 1) != 0;
    *c = saved;
    return ok;
}

// ---- the get-item panel (the game's small "Pa_PickUpWin": icon and item name on the left, no pause) for items that came
// from the other player's chest. 0x7000e7aee0(SafeString *name) (the HUD's resident screen #40; type-checked by the
// function itself). Shown one at a time while no event runs and no menu is up; dropped after 60 s. SAVAGEWIND_COOP_GETDEMO=0
// turns it off (the reference's other two routes, the GetDemo flow and the big window, are not ported: they failed there).
static uint64_t pickup_win_mem;
static bool pickup_win_show(Cpu *c, const char *name) {
    if (!pickup_win_mem) pickup_win_mem = (uint64_t)(uintptr_t)hle_alloc(0x100);
    uint64_t mem = pickup_win_mem;
    if (!mem || !in_window(LD64(G(A_SCREEN_MGR))) || strlen(name) >= 0x60) return false;
    ST64(mem, LD64(G(A_SAFESTRING_VT_SLOT)) + 0x10);
    ST64(mem + 8, mem + 0x20);
    memcpy((void *)(uintptr_t)(mem + 0x20), name, strlen(name) + 1);
    Cpu saved = *c;
    c->x[0] = mem;
    guest_call(c, G(A_PICKUP_WIN));
    bool ok = c->x[0] & 1;
    *c = saved;
    return ok;
}
static struct { char name[64]; uint64_t queued_ns; } getdemo_q[8];
static int getdemo_n;
static void getdemo_push(const char *name) {
    if (getdemo_n >= 8) return;
    snprintf(getdemo_q[getdemo_n].name, sizeof getdemo_q[0].name, "%s", name);
    getdemo_q[getdemo_n++].queued_ns = plat_now_ns();
}
static void getdemo_pop(void) {
    memmove(&getdemo_q[0], &getdemo_q[1], sizeof getdemo_q[0] * (size_t)(getdemo_n - 1));
    getdemo_n--;
}
static void getdemo_frame(Cpu *c) {
    if (!getdemo_n || framepace_in_event() || !share_in_world()) return;
    if (plat_now_ns() - getdemo_q[0].queued_ns > 60000000000ull) {
        LOG("[coop] get-item panel for %s: dropped (no calm moment in 60 s)\n", getdemo_q[0].name);
        getdemo_pop();
        return;
    }
    static uint64_t next_ns;
    if (plat_now_ns() < next_ns) return;
    next_ns = plat_now_ns() + 500000000ull;
    if (share_paused()) return;
    bool shown = pickup_win_show(c, getdemo_q[0].name);
    LOG("[coop] item from the other player's chest: %s in the pick-up panel: %s\n", getdemo_q[0].name,
        shown ? "shown" : "panel not ready, retried");
    if (shown) getdemo_pop();
}
static struct { int count; int32_t had; uint64_t until_ns; } orb_wait;  // (shared spirit orb held in a shrine)

// ---- a chest's lid for a chest the other player opened.
// The freeze bit (ENEMY_SKIP_AI) also stops the chest's model animation: an AS played on a frozen chest never moves the
// lid, and freezing holds the lid wherever it is. So the copy plays "Open", then "OpenWait" (the open pose) CHEST_LID_NS
// later, and is frozen a moment after that. While it is free our Link could open it too (the double-open softlock
// CHESTEARLY prevents): when our Link is within CHEST_LID_NEAR of it, "OpenWait" is applied at once and it is frozen
// CHEST_LID_NEAR_NS later (SAVAGEWIND_COOP_CHESTLIDNEAR=0: frozen at once, lid shut).
#define CHEST_LID_NS 6000000000ull
#define CHEST_LID_NEAR 4.0f
#define CHEST_LID_NEAR_NS 400000000ull
static struct { uint64_t a, at_ns; int stage; } chest_lid[4];
static bool chest_lid_pending(uint64_t a) {
    for (int i = 0; i < 4; i++)
        if (chest_lid[i].a == a) return true;
    return false;
}
static void chest_freeze(uint64_t a) { ST8(a + ENEMY_FLAGS, (uint8_t)(LD8(a + ENEMY_FLAGS) | ENEMY_SKIP_AI)); }
static void chest_lid_open(Cpu *c, uint64_t a) {  // play the lid, freeze later (or now: CHESTOPEN=0, we are close, list full)
    if (chest_lid_pending(a)) return;
    float dx = share_f32(a + ACTOR_MTX + 12) - share_me[0], dz = share_f32(a + ACTOR_MTX + 44) - share_me[2];
    bool near = dx * dx + dz * dz < CHEST_LID_NEAR * CHEST_LID_NEAR;
    bool lid = share_sw("SAVAGEWIND_COOP_CHESTOPEN");
    if (lid && !near) {
        for (int i = 0; i < 4; i++)
            if (!chest_lid[i].a) {
                play_as(c, a, "Open", 0, 0);
                chest_lid[i].a = a, chest_lid[i].at_ns = plat_now_ns() + CHEST_LID_NS, chest_lid[i].stage = 0;
                LOG("[coop] share: chest %llx: lid opening for the partner\n", (unsigned long long)a);
                return;
            }
    }
    if (near && lid && share_sw("SAVAGEWIND_COOP_CHESTLIDNEAR")) {
        for (int i = 0; i < 4; i++)
            if (!chest_lid[i].a) {
                play_as(c, a, "OpenWait", 0, 0);
                chest_lid[i].a = a, chest_lid[i].at_ns = plat_now_ns() + CHEST_LID_NEAR_NS, chest_lid[i].stage = 1;
                LOG("[coop] share: chest %llx: our Link is close: open pose now, locked in a moment\n", (unsigned long long)a);
                return;
            }
    }
    if (near) LOG("[coop] share: chest %llx: our Link is close: locked at once, lid not played\n", (unsigned long long)a);
    chest_freeze(a);
}
static uint64_t chest_lid_find;
static void chest_lid_seen(uint64_t a, const char *name) {
    (void)name;
    if (a == chest_lid_find) chest_lid_find |= 1;  // (marks "still loaded")
}
static void chest_lid_frame(Cpu *c) {
    // Paused time does not count (a tutorial pop-up stops the lid's AS, and the freeze then held it shut): each step waits
    // for that much running time. SAVAGEWIND_COOP_CHESTPAUSE=0: wall-clock.
    static uint64_t last_ns;
    uint64_t now_ns = plat_now_ns();
    if (last_ns && share_paused() && share_sw("SAVAGEWIND_COOP_CHESTPAUSE"))
        for (int i = 0; i < 4; i++)
            if (chest_lid[i].a) chest_lid[i].at_ns += now_ns - last_ns;
    last_ns = now_ns;
    for (int i = 0; i < 4; i++) {
        if (!chest_lid[i].a || plat_now_ns() < chest_lid[i].at_ns) continue;
        uint64_t a = chest_lid[i].a;
        if (!share_in_world()) { chest_lid[i].a = 0; continue; }
        chest_lid_find = a;
        share_walk(share_want_placed, chest_lid_seen);
        if (chest_lid_find != (a | 1)) { chest_lid[i].a = 0; continue; }  // (unloaded meanwhile: nothing to do)
        if (chest_lid[i].stage == 0) {  // (the lid is up: hold the open pose, freeze once it is applied)
            play_as(c, a, "OpenWait", 0, 0);
            chest_lid[i].stage = 1, chest_lid[i].at_ns = plat_now_ns() + 2000000000ull;
            continue;
        }
        chest_lid[i].a = 0;
        chest_freeze(a);
        LOG("[coop] share: chest %llx: lid played, frozen now\n", (unsigned long long)a);
    }
}

// A placed actor by its map HashId
static uint32_t find_hid;
static uint64_t find_hit;
static void find_hashid(uint64_t a, const char *name) {
    (void)name;
    if (!find_hit && actor_hash(share_c, a) == find_hid) find_hit = a;
}
static uint64_t find_by_hashid(uint32_t hid) {
    find_hid = hid, find_hit = 0;
    share_walk(share_want_placed, find_hashid);
    return find_hit;
}

// ---- chests the other player is opening (locked here as soon as their opening AS starts) and ours
static uint64_t chest_early_done[8];  // chests locked by chest_early_frame, newest last
static int chest_early_next;
static bool chest_early_was(uint64_t a) {
    for (int i = 0; i < 8; i++)
        if (a && chest_early_done[i] == a) return true;
    return false;
}
static float chest_near_p[3], chest_near_best;
static uint64_t chest_near_a;
static void chest_near_seen(uint64_t a, const char *name) {
    (void)name;
    float dx = share_f32(a + ACTOR_MTX + 12) - chest_near_p[0], dy = share_f32(a + ACTOR_MTX + 28) - chest_near_p[1],
          dz = share_f32(a + ACTOR_MTX + 44) - chest_near_p[2];
    float d = dx * dx + dy * dy + dz * dz;
    if (d < chest_near_best) chest_near_best = d, chest_near_a = a;
}
static uint64_t chest_nearest(const float p[3], float r) {  // (the chest within r m of p, 0: none)
    memcpy(chest_near_p, p, sizeof chest_near_p);
    chest_near_best = r * r, chest_near_a = 0;
    share_walk(share_want_chest, chest_near_seen);
    return chest_near_a;
}
static bool chest_as_name(const char *as, bool *kick) {  // (GetTreasurebox_Unlock; big iron chests are only kicked)
    *kick = !strncmp(as, "GetTreasurebox_Kick", 19);
    return !strncmp(as, "GetTreasurebox_Unlock", 21) || (*kick && share_sw("SAVAGEWIND_COOP_CHESTKICK"));
}
static bool we_open_chest_at(uint64_t chest) {  // (our Link opened one in the last 10 s, and this one is within 4 m of it)
    if (!local_chest_open_ns || plat_now_ns() - local_chest_open_ns >= 10000000000ull) return false;
    float mx = share_f32(chest + ACTOR_MTX + 12) - share_me[0], mz = share_f32(chest + ACTOR_MTX + 44) - share_me[2];
    return mx * mx + mz * mz < 16.0f;
}
static void chest_unlock(uint64_t chest);
static const char *chest_flag_of(uint32_t hid);
// A chest locked by chest_early_frame waits for the opener's flag (their item: it is opened here too) or for
// COOP_EV_CHEST_SHUT (their pouch was full: it is freed again here). When neither comes, the copy stayed locked open for
// good: no opening it here (Discord, 2026-12-04: a full pouch, three players; a locked chest that still offered it left
// our Link stuck in its scene). So each locked chest is watched: CHEST_WATCH_NS after the lock, once the opener's figure
// has played no chest-opening AS for CHEST_WATCH_CALM_NS (or is gone), and its flag is still off here, it is freed and
// can be opened again, as after COOP_EV_CHEST_SHUT. (Their item, when they got one, reaches their pouch at the pop-up
// and its flag comes then: seconds after the lock.) SAVAGEWIND_COOP_CHESTWATCH=0: off.
#define CHEST_WATCH_NS 20000000000ull
#define CHEST_WATCH_CALM_NS 3000000000ull
#define CHEST_WATCH_MAX_NS 90000000000ull  // (freed then whatever the opener's figure plays)
static struct { uint32_t hid; int f, pid; uint64_t lock_ns, calm_ns; } chest_watch[8];
static void chest_watch_add(Cpu *c, uint64_t chest, int f) {
    uint32_t hid = actor_hash(c, chest);
    if (!hid || !share_sw("SAVAGEWIND_COOP_CHESTWATCH")) return;
    int k = 0;
    for (int i = 0; i < 8; i++) {
        if (chest_watch[i].hid == hid) { k = i; break; }
        if (chest_watch[i].lock_ns < chest_watch[k].lock_ns) k = i;  // (else the oldest, or a free one: lock_ns 0)
    }
    chest_watch[k].hid = hid, chest_watch[k].f = f, chest_watch[k].pid = fig[f].pid;
    chest_watch[k].lock_ns = plat_now_ns(), chest_watch[k].calm_ns = 0;
}
static void chest_watch_drop(uint32_t hid) {
    for (int i = 0; i < 8; i++)
        if (hid && chest_watch[i].hid == hid) memset(&chest_watch[i], 0, sizeof chest_watch[i]);
}
// (every 0.25 s)
static void chest_watch_frame(Cpu *c, uint64_t now) {
    if (!share_in_world()) { memset(chest_watch, 0, sizeof chest_watch); return; }
    for (int i = 0; i < 8; i++) {
        if (!chest_watch[i].hid) continue;
        uint32_t hid = chest_watch[i].hid;
        const char *flag = chest_flag_of(hid);
        if (flag && gdt_get_bool(flag) == 1) { chest_watch_drop(hid); continue; }  // (opened here: their item came)
        int f = chest_watch[i].f;
        bool fig_there = f >= 0 && f < FIGURES && fig[f].pid == chest_watch[i].pid && fig[f].o.actor;
        uint16_t idx = fig_there ? fig[f].as[0] : 0;
        bool kick, in_chest_as = fig_there && idx && idx < (uint16_t)as_count && chest_as_name(as_names[idx], &kick);
        if (in_chest_as) chest_watch[i].calm_ns = 0;
        else if (!chest_watch[i].calm_ns) chest_watch[i].calm_ns = now;
        // (a lock from this frame's events was stamped after `now`: age 0, not a wrapped 2^64 that freed it at once - seen
        // 2026-12-18 with a PC partner: "opened it 18446744074 s ago", our copy openable while theirs was opening)
        uint64_t age = now > chest_watch[i].lock_ns ? now - chest_watch[i].lock_ns : 0;
        bool calm = chest_watch[i].calm_ns && now - chest_watch[i].calm_ns >= CHEST_WATCH_CALM_NS;
        if (!(age >= CHEST_WATCH_MAX_NS || (age >= CHEST_WATCH_NS && calm))) continue;
        int pid = chest_watch[i].pid;
        uint64_t chest = find_by_hashid(hid);
        chest_watch_drop(hid);
        if (!chest) continue;  // (unloaded: a fresh copy is not locked)
        if (we_open_chest_at(chest)) continue;  // (our Link opens it right now: its own scene runs)
        LOG("[coop] share: chest %s: player %d opened it %.0f s ago and its flag never reached us (no item taken there?):"
            " ours is free, openable again\n", flag ? flag : "?", pid, (double)age / 1e9);
        chest_unlock(chest);
    }
}
// The partner's Link plays a chest-opening AS (our figure of it was told to): the chest nearest it, within 2.5 m, is
// locked here and its lid opens, before its flag turns on at the end of their opening scene. SAVAGEWIND_COOP_CHESTEARLY=0:
// off; _CHESTALL=0: the unlock AS only, not the kick.
static void chest_early_frame(Cpu *c) {
    static uint16_t last_as[FIGURES];
    static uint8_t last_seq[FIGURES];
    if (!share_in_world()) memset(chest_early_done, 0, sizeof chest_early_done);  // (addresses get reused after a load)
    if (!share_in_world() || !share_sw("SAVAGEWIND_COOP_CHESTEARLY")) return;
    for (int f = 0; f < FIGURES; f++) {
        if (fig[f].pid < 0 || !fig[f].o.actor) { last_as[f] = 0; continue; }
        uint16_t idx = fig[f].as[0];
        bool again = idx && idx == last_as[f] && fig[f].seq[0] != last_seq[f];
        bool started = idx && (idx != last_as[f] || again);
        last_as[f] = idx, last_seq[f] = fig[f].seq[0];
        bool kick;
        if (!started || idx >= (uint16_t)as_count || !chest_as_name(as_names[idx], &kick)) continue;
        if (kick && !share_sw("SAVAGEWIND_COOP_CHESTALL")) continue;
        uint64_t chest = chest_nearest(fig[f].pos, 2.5f);
        if (!chest) {
            LOG("[coop] share: player %d plays a chest-opening AS but no chest is within 2.5 m of them here\n", fig[f].pid);
            continue;
        }
        if (chest_early_was(chest) || chest_lid_pending(chest)) continue;  // (already locked: e.g. Unlock, then Kick)
        if (we_open_chest_at(chest)) {
            LOG("[coop] share: player %d opens the chest we are opening too: left alone\n", fig[f].pid);
            continue;
        }
        chest_lid_open(c, chest);
        chest_early_done[chest_early_next] = chest, chest_early_next = (chest_early_next + 1) % 8;
        chest_watch_add(c, chest, f);
        LOG("[coop] share: player %d opens a chest (%llx, %s): locked here, lid opening\n", fig[f].pid,
            (unsigned long long)chest, kick ? "kick" : "unlock");
    }
}

// Our own chest. (a) The partner's "got item" panel used to come only when the opener closed the item pop-up: the share
// went out when the chest's flag turned on, at the END of the opening scene. The item reaches our pouch when the pop-up
// appears. So while our Link opens a chest, the first item that reaches the pouch sends the chest's flag and its items at
// once (acq.early); the flag turning on later sends nothing more. SAVAGEWIND_COOP_CHESTITEMEARLY=0: at the flag.
// (b) A full pouch: the game shows the item, puts it back and closes the chest again; no item, no flag. The partner's
// copy, locked open by chest_early_frame, would stay open: when our opening scene ends without the chest's flag (and no
// item reached the pouch) we send COOP_EV_CHEST_SHUT and their copy closes. SAVAGEWIND_COOP_CHESTSHUT=0: off.
static struct {
    uint64_t a, start_ns, calm_ns;
    uint32_t hid;
    float pos[3];
    char flag[96];
    bool event_seen, early_sent;
} chest_mine;
static const char *chest_flag_of(uint32_t hid) {  // (the chest's flag name, from the placed actors we name)
    for (int k = 0; k < named_n; k++)
        if (named[k].hashid == hid && strstr(named[k].name, "_TBox_")) return named[k].name;
    return NULL;
}
static void chest_mine_end(const char *why) {
    if (chest_mine.a)
        LOG("[coop] share: our chest %s: %s\n", chest_mine.flag[0] ? chest_mine.flag : "(no flag name)", why);
    memset(&chest_mine, 0, sizeof chest_mine);
}
// (every 0.25 s)
static void chest_mine_frame(Cpu *c, uint64_t now) {
    static bool was_opening;
    bool opening = local_chest_open_ns && now - local_chest_open_ns < 400000000ull;
    bool started = opening && !was_opening;
    was_opening = opening;
    if (!share_in_world()) { memset(&chest_mine, 0, sizeof chest_mine); return; }
    if (!share_sw("SAVAGEWIND_COOP_CHESTITEMEARLY") && !share_sw("SAVAGEWIND_COOP_CHESTSHUT")) return;
    if (started && !chest_mine.a) {
        uint64_t chest = chest_nearest(share_me, 2.5f);
        uint32_t hid = chest ? actor_hash(c, chest) : 0;
        const char *flag = hid ? chest_flag_of(hid) : NULL;
        if (!chest || !flag) {
            LOG("[coop] share: our Link opens a chest, but %s\n", !chest ? "none is within 2.5 m" : "its flag name is not known");
            return;
        }
        if (gdt_get_bool(flag) == 1) return;  // (opened before: nothing to share)
        chest_mine.a = chest, chest_mine.hid = hid, chest_mine.start_ns = now;
        chest_mine.pos[0] = share_f32(chest + ACTOR_MTX + 12), chest_mine.pos[1] = share_f32(chest + ACTOR_MTX + 28),
        chest_mine.pos[2] = share_f32(chest + ACTOR_MTX + 44);
        snprintf(chest_mine.flag, sizeof chest_mine.flag, "%s", flag);
        LOG("[coop] share: our Link opens %s: its item is shared when it reaches the pouch\n", flag);
        return;
    }
    if (!chest_mine.a) return;
    bool in_ev = framepace_in_event();
    if (in_ev) chest_mine.event_seen = true, chest_mine.calm_ns = 0;
    if (gdt_get_bool(chest_mine.flag) == 1) { chest_mine_end("opened (its flag is on)"); return; }
    if (chest_mine.event_seen && !in_ev) {
        if (!chest_mine.calm_ns) chest_mine.calm_ns = now;
        else if (now - chest_mine.calm_ns > 2000000000ull) {
            if (chest_mine.early_sent) { chest_mine_end("scene over, item shared, flag still off"); return; }
            CoopChestShut e = {chest_mine.hid, share_area(NULL, 0), {chest_mine.pos[0], chest_mine.pos[1], chest_mine.pos[2]}, 0};
            bool sent = share_sw("SAVAGEWIND_COOP_CHESTSHUT") && coop_chest_shut_ok(&e) &&
                        coop_net_send_event(COOP_EV_CHEST_SHUT, &e, sizeof e);
            chest_mine_end(sent ? "closed again without its item (pouch full?): the partner's copy closes too"
                                : "closed again without its item (pouch full?): nobody told");
            return;
        }
    }
    if (!chest_mine.event_seen && now - chest_mine.start_ns > 10000000000ull) { chest_mine_end("no opening scene: forgotten"); return; }
    if (now - chest_mine.start_ns > 120000000000ull) chest_mine_end("still not opened after 2 min: forgotten");
}
// While our chest opens: an item that reached the pouch opens its acquisition at once (before the diff)
static void chest_mine_pouch(uint64_t now, const struct PouchCount *cur, int cn) {
    if (!chest_mine.a || chest_mine.early_sent || acq.open || cn < 0 || pouch_prev_n < 0 ||
        !share_sw("SAVAGEWIND_COOP_CHESTITEMEARLY"))
        return;
    bool gain = false;
    for (int i = 0; i < cn && !gain; i++) {
        int32_t before = 0;
        for (int j = 0; j < pouch_prev_n; j++)
            if (!strcmp(pouch_prev[j].name, cur[i].name)) before = pouch_prev[j].count;
        gain = cur[i].count > before && strncmp(cur[i].name, "Item_Cook_", 10) && !drops_owns_gain(cur[i].name, now);
    }
    if (!gain) return;
    acq_send();
    memset(&acq, 0, sizeof acq);
    acq.open = true, acq.early = true, acq.opened_ns = now;
    memcpy(acq.w.pos, share_me, 12);
    acq.w.hashid = chest_mine.hid;
    acq.w.area = share_area(NULL, 0);
    snprintf(acq.w.flag, sizeof acq.w.flag, "%s", chest_mine.flag);
    chest_mine.early_sent = true;
    chest_early_sent_crc = crc_of(chest_mine.flag), chest_early_sent_ns = now;
    LOG("[coop] share: %s - its item reached our pouch (the pop-up): shared now\n", chest_mine.flag);
}
// The other player's chest closed again with its item refused (COOP_EV_CHEST_SHUT): our copy, locked open by
// chest_early_frame, is freed and can be opened again.
static void chest_shut_ev(Cpu *c, const uint8_t *data, int len) {
    if (len != (int)sizeof(CoopChestShut) || !share_in_world()) return;
    CoopChestShut e;
    memcpy(&e, data, sizeof e);
    if (!coop_chest_shut_ok(&e)) { LOG("[coop] share: bad chest-closed event dropped\n"); return; }
    if (!share_sw("SAVAGEWIND_COOP_CHESTSHUT") || e.area != share_area(NULL, 0)) return;
    uint64_t chest = find_by_hashid(e.hash);
    const char *flag = chest_flag_of(e.hash);
    if (!chest) { LOG("[coop] share: the other player's chest %u closed again: not loaded here\n", e.hash); return; }
    if (flag && gdt_get_bool(flag) == 1) {
        LOG("[coop] share: the other player's chest %s closed again, but it is opened here: left open\n", flag);
        return;
    }
    if (we_open_chest_at(chest)) {
        LOG("[coop] share: the other player's chest %u closed again: we are opening it ourselves, left alone\n", e.hash);
        return;
    }
    chest_watch_drop(e.hash);
    chest_unlock(chest);
    LOG("[coop] share: the other player's chest %s closed again (item refused there): ours is free, openable again\n",
        flag ? flag : "?");
}
// Our copy of a chest locked open for the other player (chest_early_frame / chest_lid_open): free again, so our Link can
// open it. Its lid stays up until then: a closing AS ("Close", or the "CloseWait" pose) played on a freed shrine iron
// chest lifted the whole chest about 2 m into the air, where it stayed (POCO + S23, Dungeon024, 2026-12-04); freed
// without one, it stays put and opens normally.
static void chest_unlock(uint64_t chest) {
    for (int i = 0; i < 8; i++)
        if (chest_early_done[i] == chest) chest_early_done[i] = 0;
    for (int i = 0; i < 4; i++)
        if (chest_lid[i].a == chest) chest_lid[i].a = 0;
    ST8(chest + ENEMY_FLAGS, (uint8_t)(LD8(chest + ENEMY_FLAGS) & ~ENEMY_SKIP_AI));
}

// An item shared by the other player into our pouch (the game's pouch add), kept out of our own pouch diff. A weapon: the first
// bn with their bonus and durability (coop_bonus.inc; one that does not fit is put down as a plain one).
static void give_shared_item(Cpu *c, const char *name, int count, const CoopBonus *b, int bn) {
    if (!world_safestring(name)) return;
    int32_t had = pouch_count_of(name);
    pouch_add(c, name, count, b, bn);
    bonus_sync(name);
    int32_t now_has = pouch_count_of(name);
    // Our own pouch diff must not count it: when an acquisition of ours is open at the same time, it took the received
    // item as ours and sent it back, and the other game's acquisition sent that one back again (the reference's two-game
    // test, armor x2 in both). The item goes into the "before" snapshot.
    int32_t gained = now_has > had ? now_has - had : count;
    if (pouch_prev_n >= 0) {
        int k = 0;
        while (k < pouch_prev_n && strcmp(pouch_prev[k].name, name)) k++;
        if (k == pouch_prev_n && pouch_prev_n < POUCH_MAX) {
            snprintf(pouch_prev[k].name, sizeof pouch_prev[k].name, "%s", name);
            pouch_prev[k].count = 0;
            pouch_prev_n++;
        }
        if (k < pouch_prev_n) pouch_prev[k].count += gained;
    }
    LOG("[coop] share from the other player: got %s x%d (pouch %d -> %d)\n", name, count, had, now_has);
    // A weapon / shield / bow that did not fit is put on the ground at our Link instead, as the game does with a chest
    // item that does not fit. SAVAGEWIND_COOP_FULLDROP=0: off.
    if (now_has <= had && !strncmp(name, "Weapon_", 7) && share_sw("SAVAGEWIND_COOP_FULLDROP")) {
        float p[3];
        static uint64_t drop_ns;
        uint64_t now = plat_now_ns();
        if (player_pos(p) && now - drop_ns > 1000000000ull) {  // (at most one a second, whatever the others send)
            drop_ns = now;
            p[1] += 1.0f;
            uint64_t a = spawn_now(c, name, p);
            LOG("[coop] share from the other player: %s did not fit in the pouch: put on the ground here (%s)\n", name,
                a ? "made" : "refused");
        }
    }
}

// (sessions) A flag of the one world, without its items. Into the flag diff's baseline too: not ours to send.
static void share_flag_only(Cpu *c, const EvWorld *w, int origin) {
    uint64_t mgr = LD64(G(A_GDT_MGR)), tp = in_window(mgr) ? LD64(mgr + 0xc00) : 0;
    if (!in_window(tp) || (chest_mine.a && !strcmp(chest_mine.flag, w->flag))) return;  // (our own chest scene sets its flag)
    uint32_t count = LD32(tp + 0x08), crc = crc_of(w->flag);
    uint64_t ptrs = LD64(tp + 0x10);
    for (uint32_t i = 0; i < count && i < FLAG_MAX && in_window(ptrs); i++) {
        uint64_t f = LD64(ptrs + 8ull * i);
        if (!in_window(f) || LD32(f + 0xc) != crc) continue;
        if (LD8(f + 0xb) & 1) return;
        gdt_set_bool(c, w->flag, true);
        if (i < (uint32_t)flag_n) flag_val[i] = 1;
        uint64_t a = w->hashid ? find_by_hashid(w->hashid) : 0;
        if (a && strstr(w->flag, "_TBox_")) {
            if (!chest_early_was(a)) chest_lid_open(c, a);
        } else if (a) share_despawn(c, a);
        LOG("[coop] share: %s set (player %d, elsewhere in this world)%s\n", w->flag, origin, a ? ", its actor too" : "");
        return;
    }
}

// What another player may name: the game's own actor / flag alphabet
static bool share_text_ok(const char *s) {
    size_t n = 0;
    for (; s[n]; n++)
        if (!((s[n] >= 'A' && s[n] <= 'Z') || (s[n] >= 'a' && s[n] <= 'z') || (s[n] >= '0' && s[n] <= '9') || s[n] == '_')) return false;
    return n >= 3;
}
// A flag a sender's game can have sent: one we know here, or a placed thing's "<area kind>_..._<its HashId>"
static void beast_appear_from_partner(const char *flag, uint32_t area, int origin);  // (coop_beast.inc)
static bool share_flag_ok(const EvWorld *w) {
    if (!share_text_ok(w->flag)) return false;
    if (!strcmp(w->flag, "Appear_PGanonWater") || !strcmp(w->flag, "Appear_PGanonFire") ||
        !strcmp(w->flag, "Appear_PGanonWind") || !strcmp(w->flag, "Appear_PGanonElectric"))
        return true;  // (the beast catch-up's boss fight: never set raw, share_event starts our own)
    uint32_t crc = crc_of(w->flag);
    for (int k = 0; k < named_n; k++)
        if (named[k].crc == crc) return true;
    if (!w->hashid || (strncmp(w->flag, "MainField_", 10) && strncmp(w->flag, "CDungeon_", 9) &&
                       strncmp(w->flag, "MainFieldDungeon_", 17))) return false;
    char tail[16];
    int t = snprintf(tail, sizeof tail, "_%u", w->hashid), n = (int)strlen(w->flag);
    return n > t && !strcmp(w->flag + n - t, tail);
}
static bool share_item_ok(const char *name) {
    static const char *const kinds[] = {"Item_", "Armor_", "Obj_", "Animal_Insect_", "PlayerStole2", "Get_", "BeeHome", "Electric_Relic",
                                        "NormalArrow", "FireArrow", "IceArrow", "ElectricArrow", "BombArrow_A", "AncientArrow", "KeySmall"};
    if (!share_text_ok(name)) return false;
    if (!strncmp(name, "Weapon_", 7)) {  // (a real one: the overlay has a puppet of every weapon)
        char puppet[48];
        gear_puppet(COOP_GEAR_SHIELD, name, puppet);  // (as a shield: no stand-in sword for an unknown name)
        return puppet[0] != 0;
    }
    for (size_t i = 0; i < sizeof kinds / sizeof *kinds; i++)
        if (!strncmp(name, kinds[i], strlen(kinds[i]))) return true;
    return false;
}

// (FOUNDRUPEES / SMALLKEY) a partner's chest rupees into our wallet, its small keys into this map's key count; kept out of
// our own diff (into the "before" values, as a pouch item goes into pouch_prev).
static void share_found_give(Cpu *c, const char *name, int count) {
    if (!strcmp(name, COOP_ITEM_SMALLKEY)) {
        int32_t before = -1;
        if (count > 9 || !smallkey_call(c, 0, &before)) {
            LOG("[coop] share from the other player: small key x%d: we are not in a shrine / beast (or SMALLKEY off): not added\n", count);
            return;
        }
        smallkey_call(c, count, NULL);
        // (the count shows them only a moment later - the PC read "0 -> 0" right after its add, 2026-12-18, then had 1: the
        // rise is taken out of our diff when share_frame sees it, else an open chest of ours would send them back)
        keys_pend += count, keys_pend_ns = plat_now_ns();
        LOG("[coop] share from the other player: got small key x%d (this map had %d)\n", count, (int)before);
        return;
    }
    int32_t before = 0;
    if (!foundrupees_on() || !gdt_get_s32(COOP_ITEM_RUPEES, &before) || before < 0) {
        LOG("[coop] share from the other player: rupees x%d: our wallet is not readable (or FOUNDRUPEES off): not added\n", count);
        return;
    }
    int32_t target = before + count > 999999 ? 999999 : before + count, got = target - before;
    bool ok = gdt_set_s32(c, COOP_ITEM_RUPEES, target);
    if (ok && rupee_prev >= 0) rupee_prev += got;
    if (ok && rupee_buf_ns) rupee_buf_base += got;
    LOG("[coop] share from the other player: got rupees x%d (wallet %d -> %d)%s\n", count, (int)before, (int)target,
        ok ? "" : ": the game refused it");
}

// ---- a peer's event (game thread)
static void share_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin) {
    if (origin < 0 || origin >= COOP_MAX_PLAYERS) return;
    if (type == EV_WORLD && len == (int)sizeof(EvWorld)) {
        EvWorld w;
        memcpy(&w, data, sizeof w);
        w.flag[sizeof w.flag - 1] = 0;
        peer_w[origin].chest = false, peer_w[origin].items = 0;
        if (!share_flag_ok(&w)) {
            static unsigned logs;
            if (logs++ < 20) LOG("[coop] share: player %d sent a flag that is not a shared one: ignored\n", origin);
            peer_w[origin].taken = false;
            return;
        }
        for (int i = 0; i < 3; i++)
            if (!isfinite(w.pos[i]) || fabsf(w.pos[i]) > 100000.0f) { peer_w[origin].taken = false; return; }
        if (!strncmp(w.flag, "Open_Dungeon", 12) || !strncmp(w.flag, "Enter_Dungeon", 13)) {  // (shrine entrance: later slice)
            peer_w[origin].taken = false;
            return;
        }
        if (!strncmp(w.flag, "Appear_PGanon", 13)) {  // (never set raw: it starts our own boss fight, coop_beast.inc)
            peer_w[origin].taken = false;
            if (w.area && share_in_world()) beast_appear_from_partner(w.flag, w.area, origin);
            return;
        }
        if (!w.area) {  // (the host's journal)
            peer_w[origin].taken = false;
            if (share_in_world() && coop_session_flag_only(&w, origin)) share_flag_only(c, &w, origin);
            return;
        }
        // (the area the flag turned on in, sent with it: the other player may have left it since, e.g. a shrine's clear
        // goes out once they ride back up)
        char area[96];
        bool same_area = w.area == share_area(area, sizeof area);
        float dx = w.pos[0] - share_me[0], dy = w.pos[1] - share_me[1], dz = w.pos[2] - share_me[2];
        float d = sqrtf(dx * dx + dy * dy + dz * dz), d_xz = sqrtf(dx * dx + dz * dz);
        // A shrine's clear (spirit orb) and its treasure: for anyone inside the same shrine, at any distance (both
        // arrived at the same trial; shrines are often wider than the radius). For story / tower / quest flags (no
        // HashId), horizontal distance counts so a partner at the base of a 70 m Sheikah Tower still gets the flags that
        // fire after the cutscene moves Link to the top.
        bool whole_shrine = same_area && !strncmp(area, "CDungeon", 8) &&
                            (!strncmp(w.flag, "Clear_Dungeon", 13) || !strncmp(w.flag, "CompleteTreasure_Dungeon", 24) ||
                             (w.hashid && !strncmp(w.flag, "CDungeon_TBox_", 14)));  // (a shrine's chests: as its treasure)
        float dist_check = (!w.hashid && fabsf(dy) < 120.0f) ? d_xz : d;
        bool whole_beast = same_area && beast_on() && !strncmp(area, "MainFieldDungeon/Remains", 24);
        bool whole_castle = same_area && !w.hashid && castle_whole(w.pos, share_me);
        peer_w[origin].taken = share_in_world() && same_area && (dist_check < share_radius() || whole_shrine || whole_beast || whole_castle);
        if (!peer_w[origin].taken && share_in_world() && coop_session_flag_only(&w, origin)) {  // (a guest in our world, far away)
            share_flag_only(c, &w, origin);
            coop_session_world_flag(&w, origin);
            return;
        }
        if (!peer_w[origin].taken) {
            // A chest opened by a player too far away for its items: still opened here (flag set, our copy locked), its
            // items not given. SAVAGEWIND_COOP_CHESTFAR=0: left closed here.
            if (w.hashid && strstr(w.flag, "_TBox_") && same_area && share_in_world() &&
                share_sw("SAVAGEWIND_COOP_CHESTFAR") && gdt_get_bool(w.flag) == 0) {
                gdt_set_bool(c, w.flag, true);
                applied[applied_next].crc = crc_of(w.flag), applied[applied_next].at_ns = plat_now_ns();
                applied_next = (applied_next + 1) % 64;
                uint64_t chest = find_by_hashid(w.hashid);
                if (chest && !chest_early_was(chest)) chest_lid_open(c, chest);
                LOG("[coop] share from the other player: %s - %.0f m away: chest opened here too%s, items not given\n",
                    w.flag, d, chest ? " (ours locked)" : "");
                return;
            }
            LOG("[coop] share from the other player: %s - not here (%.0f m away%s)\n", w.flag, d,
                same_area ? "" : ", another area");
            return;
        }
        // Both players opened the same chest within a second: each game gave its own item, then took the other's too (the
        // reference's first two-PC session). A chest or placed item whose flag is already on here was already taken here
        // (by us, or shared earlier): its items are not given again. The same for a shrine's clear (our own closing
        // scene already gave our spirit orb).
        if ((w.hashid || !strncmp(w.flag, "Clear_Dungeon", 13)) && gdt_get_bool(w.flag) == 1) {
            peer_w[origin].taken = false;
            LOG("[coop] share from the other player: %s - already taken here too (both took it): items not given twice\n",
                w.flag);
            return;
        }
        // If our Link is opening a chest right now (its opening AS within the last 10 s) and this chest is within 4 m of
        // it, it is ours being opened: leave the chest alone and take none of their items (our own scene gives ours; the
        // other game skips ours since its flag is on). Freezing it mid-scene softlocked the reference. CHESTBOTH=0: off.
        if (w.hashid && strstr(w.flag, "_TBox_") && share_sw("SAVAGEWIND_COOP_CHESTBOTH") && local_chest_open_ns &&
            plat_now_ns() - local_chest_open_ns < 10000000000ull) {
            uint64_t chest = find_by_hashid(w.hashid);
            if (chest && we_open_chest_at(chest)) {
                peer_w[origin].taken = false;
                LOG("[coop] share from the other player: %s - we are opening it ourselves right now: chest left alone, "
                    "their items not given\n", w.flag);
                return;
            }
        }
        peer_w[origin].chest = w.hashid && strstr(w.flag, "_TBox_");
        bool was_off = gdt_get_bool(w.flag) == 0;  // (-1: the game has no such flag)
        gdt_set_bool(c, w.flag, true);
        chest_watch_drop(w.hashid);  // (a chest of theirs opened here too: no longer waiting for it)
        coop_session_world_flag(&w, origin);
        applied[applied_next].crc = crc_of(w.flag), applied[applied_next].at_ns = plat_now_ns();
        applied_next = (applied_next + 1) % 64;
        // A placed item / weapon the other player picked up: gone here too (its actor; the flag keeps it gone).
        uint64_t gone = 0;
        bool locked = false;
        if (w.hashid && !strstr(w.flag, "_TBox_")) {
            uint64_t a = find_by_hashid(w.hashid);
            if (a && share_despawn(c, a)) gone = a;
        } else if (w.hashid) {
            // Our copy of the chest: the game read its flag when it loaded it, so it still shows closed, and opening it
            // gave the item a second time. Freeze it (the actor freeze bit): it cannot be opened now and shows opened from
            // the next load on; its lid opens.
            uint64_t chest = find_by_hashid(w.hashid);
            if (chest) {
                if (!chest_early_was(chest)) chest_lid_open(c, chest);
                else if (!chest_lid_pending(chest)) chest_freeze(chest);
                locked = true;
            }
        }
        // A Korok found together: our "Koroks found" total (HiddenKorok_Number, the album / map count) goes up too.
        // SAVAGEWIND_COOP_KOROKCOUNT=0: off.
        int32_t kn = 0;
        if (was_off && strstr(w.flag, "_Npc_HiddenKorok") && share_sw("SAVAGEWIND_COOP_KOROKCOUNT") &&
            gdt_get_s32("HiddenKorok_Number", &kn) && kn >= 0 && kn < 900) {
            bool ok = gdt_set_s32(c, "HiddenKorok_Number", kn + 1);
            LOG("[coop] korok: Koroks found %d -> %d%s\n", kn, kn + 1, ok ? "" : " (set refused)");
        }
        LOG("[coop] share from the other player: %s (%.0f m away): flag set%s\n", w.flag, d,
            gone ? ", its actor removed here" : locked ? ", our chest locked" : "");
    } else if (type == COOP_EV_CHEST_SHUT) {  // (a chest closed again there, its item refused)
        chest_shut_ev(c, data, len);
    } else if (type == EV_ITEM && len == (int)sizeof(EvItem)) {
        EvItem it;
        memcpy(&it, data, sizeof it);
        CoopBonus bonus[COOP_BONUS_MAX];
        int bonus_n = bonus_take(it.name, sizeof it.name, bonus);
        it.name[sizeof it.name - 1] = 0;
        if (!peer_w[origin].taken || it.count <= 0 || it.count > 999) return;
        if (!strcmp(it.name, COOP_ITEM_RUPEES) || !strcmp(it.name, COOP_ITEM_SMALLKEY)) {  // (not pouch items: their own count)
            share_found_give(c, it.name, it.count);
            return;
        }
        if (++peer_w[origin].items > ACQ_ITEMS) return;
        if (!share_item_ok(it.name)) {
            static unsigned logs;
            if (logs++ < 20) LOG("[coop] share: player %d sent an item name that is not one: ignored\n", origin);
            return;
        }
        // A shared spirit orb that arrives while we are in a shrine waits until we leave it (or 3 min): our own closing
        // scene may give us one meanwhile, then the shared one is not given. SAVAGEWIND_COOP_ORBWAIT=0: off.
        char area[96];
        share_area(area, sizeof area);
        if (!strcmp(it.name, "Obj_DungeonClearSeal") && !strncmp(area, "CDungeon", 8) && share_sw("SAVAGEWIND_COOP_ORBWAIT")) {
            orb_wait.count += it.count, orb_wait.had = pouch_count_of(it.name), orb_wait.until_ns = plat_now_ns() + 180000000000ull;
            LOG("[coop] share from the other player: spirit orb x%d waits until we leave the shrine (we have %d)\n",
                it.count, orb_wait.had);
            return;
        }
        int32_t had = pouch_count_of(it.name);
        give_shared_item(c, it.name, it.count, bonus, bonus_n);
        if (peer_w[origin].chest && pouch_count_of(it.name) != had && share_sw("SAVAGEWIND_COOP_GETDEMO")) getdemo_push(it.name);
    }
}

static bool share_own_crc(uint32_t crc) {
    for (int k = 0; k < named_n; k++)
        if (named[k].crc == crc) return coop_session_own_flag(named[k].name);
    return false;
}
// The bool flags that turned on since the last look: one of ours opens an acquisition.
static void world_flags(uint64_t now) {
    uint64_t mgr = LD64(G(A_GDT_MGR)), tp = in_window(mgr) ? LD64(mgr + 0xc00) : 0;
    if (!in_window(tp)) return;
    uint32_t count = LD32(tp + 0x08);
    uint64_t ptrs = LD64(tp + 0x10);
    if (!count || count > FLAG_MAX || !in_window(ptrs)) return;
    bool baseline = (int)count != flag_n;
    for (uint32_t i = 0; i < count; i++) {
        uint64_t f = LD64(ptrs + 8ull * i);
        uint8_t v = in_window(f) ? (LD8(f + 0xb) & 1) : 0;
        if (!baseline && v && !flag_val[i]) {
            uint32_t crc = LD32(f + 0xc);
            bool ours = coop_net_is_host() || !share_own_crc(crc);  // (a guest's paraglider, runes: its Link's, not the world's)
            for (int k = 0; k < 64; k++)
                if (applied[k].crc == crc && now - applied[k].at_ns < 30000000000ull) ours = false;
            const struct Named *nm = NULL;
            for (int k = 0; k < named_n && !nm; k++)
                if (named[k].crc == crc) nm = &named[k];
            if (ours && nm && crc == chest_early_sent_crc && now - chest_early_sent_ns < 300000000000ull) {
                LOG("[coop] share: %s turned on here (already shared when its item reached the pouch)\n", nm->name);
                chest_early_sent_crc = 0;
            } else if (ours && nm) {
                acq_send();  // (one still open goes first)
                memset(&acq, 0, sizeof acq);
                acq.open = true, acq.opened_ns = now;
                memcpy(acq.w.pos, share_me, 12);
                acq.w.hashid = nm->hashid;
                acq.w.area = share_area(NULL, 0);
                snprintf(acq.w.flag, sizeof acq.w.flag, "%s", nm->name);
                LOG("[coop] share: %s turned on here\n", nm->name);
            }
        }
        flag_val[i] = v;
    }
    flag_n = (int)count;
}

static void share_flags_reset(void) { flag_n = 0, pouch_prev_n = -1, acq.open = false, rupee_prev = -1, rupee_buf_ns = 0, keys_prev = -1, keys_pend = 0; }

// A save load (coop_world.inc load_frame): the save's flags and the ones the game sets after it went out as just earned,
// the save's whole pouch as a chest's items (POCO, 2026-11-29). Nothing is compared, sent or applied until it is over.
static bool share_loading(void) {
    static uint32_t seen;
    static bool was;
    if (load_count != seen) {
        seen = load_count;
        if (acq.open) LOG("[coop] share: %s dropped: a save is being loaded\n", acq.w.flag);
        memset(&chest_mine, 0, sizeof chest_mine);
        share_flags_reset();
    }
    if (was && !load_on) share_flags_reset();
    was = load_on;
    return load_on;
}

// (rt_coop_frame: no world: loading, or the title screen)
static void share_not_in_world(void) {
    if (share_world_since) share_flags_reset();
    share_world_since = 0;
    local_chest_open_ns = 0;
}

// (coop_reset: the game rebooted, its actors and guest memory are gone)
static void share_reset(void) {
    share_flags_reset();
    named_n = 0;
    memset(chest_lid, 0, sizeof chest_lid), memset(chest_early_done, 0, sizeof chest_early_done);
    memset(&chest_mine, 0, sizeof chest_mine), memset(&orb_wait, 0, sizeof orb_wait);
    memset(applied, 0, sizeof applied);
    getdemo_n = 0;
    world_mem = pickup_win_mem = bonus_mem = 0;
    bonus_prev.n = 0;
    share_world_since = local_chest_open_ns = 0;
    memset(peer_w, 0, sizeof peer_w);
    chest_early_sent_crc = 0;
}

// Every frame (game thread, with a world up): our Link's chest AS, the events, the flag / pouch diff 4 times a second
// (the other subsystems' events: coop_arrows.inc, coop_shots.inc)
static void arrows_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin);
static void shots_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin);
static void gbm_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin);  // coop_beams.inc
static void thrown_event(uint16_t type, const uint8_t *data, int len, int origin);  // coop_thrown.inc
static void marks_event(Cpu *c, uint16_t type, const uint8_t *data, int len, int origin);  // coop_marks.inc
static void celem_foe_hit(unsigned arrow);  // coop_elem.inc (used by coop_arrows.inc / coop_shots.inc)
static void share_frame(Cpu *c, uint64_t pinfo, const float me[3]) {
    static uint64_t next_ns, named_ns, log_ns;
    static uint32_t area_was;
    uint64_t now = plat_now_ns();
    share_c = c;
    memcpy(share_me, me, sizeof share_me);
    if (!share_world_since) share_world_since = now;
    uint64_t pa = LD64(pinfo + PINFO_PLAYER);
    if (in_window(pa)) {  // (our Link opens a chest: GetTreasurebox_Unlock; big iron chests are only kicked)
        bool kick;
        if (chest_as_name(as_layer_name(as_layer_rec(pa, 0, 0)), &kick)) local_chest_open_ns = now;
    }
    if (share_loading()) return;
    if (!share_on() || !enemies_ready()) {  // (the events still wait in the queue while we load; with sharing off drop them)
        uint16_t type;
        int len, origin;
        uint8_t data[COOP_EVENT_DATA];
        for (int i = 0; i < 8 && share_in_world() && coop_net_next_event_from(&type, data, &len, &origin); i++) {}
        return;
    }
    chest_early_frame(c);
    chest_lid_frame(c);
    getdemo_frame(c);
    if (orb_wait.count && share_in_world()) {  // (a shared spirit orb held while we were in the shrine)
        char area[96];
        share_area(area, sizeof area);
        if (strncmp(area, "CDungeon", 8) || now > orb_wait.until_ns) {
            int32_t now_has = pouch_count_of("Obj_DungeonClearSeal");
            int got_own = now_has > orb_wait.had ? now_has - orb_wait.had : 0;
            int give = orb_wait.count - got_own;
            LOG("[coop] shared spirit orb x%d: our own scene gave %d meanwhile: %d given now\n", orb_wait.count, got_own,
                give > 0 ? give : 0);
            if (give > 0) give_shared_item(c, "Obj_DungeonClearSeal", give, NULL, 0);
            orb_wait.count = 0;
        }
    }
    char area[96];
    uint32_t here = share_area(area, sizeof area);
    if (here != area_was) {
        // One still open goes out first (it carries its own area): a shrine's clear scene ends with the ride back up, and
        // that area change used to drop the clear.
        acq_send();
        share_flags_reset();
        named_n = 0;
        named_story();
        area_was = here;
    }
    if (!share_in_world()) return;
    {   // (events wait in the queue while we load)
        uint16_t type;
        int len, origin = 0;
        uint8_t data[COOP_EVENT_DATA];
        // (and until the flags have their baseline: one set before it showed as just turned on here, and went out again)
        for (int i = 0; i < 8 && flag_n > 0 && coop_net_next_event_from(&type, data, &len, &origin); i++) {
            if (getenv("LARECOMP_COOP_EVLOG")) LOG("[coop] share: event type %u len %d from player %d\n", type, len, origin);
            share_event(c, type, data, len, origin);
            drops_event(c, type, data, len), story_event(c, type, data, len, origin);
            fauna_event(c, type, data, len, origin), eweapon_event(type, data, len);
            trees_event(c, type, data, len, origin), cfire_event(c, type, data, len, origin), gusts_event(c, type, data, len, origin);
            beast_event(type, data, len), lightning_event(c, type, data, len), dish_event(type, data, len, origin);
            if (type == COOP_EV_GYRO) gyro_ev(data, len, origin);
            arrows_event(c, type, data, len, origin), shots_event(c, type, data, len, origin), gbm_event(c, type, data, len, origin);
            thrown_event(type, data, len, origin);
            pvp_event(c, type, data, len, origin), marks_event(c, type, data, len, origin);
            if (type == COP_EV_SWITCH || type == COP_EV_SWITCH_HIT) switches_event(type, data, len, origin);
            else if (type == COOP_EV_WATERPUZ) water_event(data, len);
            else if (type == OBJECTS_EV) objects_ev(c, data, len, origin);
            else if (type == COOP_EV_ICE) ice_ev(c, data, len);
            else if (type == COOP_EV_AREAFX) runes_areafx_ev(c, data, len, origin);  // (its kind 2; 4 / 5: arrows, shots)
        }
    }
    if (now < next_ns) return;
    next_ns = now + 250000000ull;
    if (now >= named_ns) {  // the placed things around us, by flag name
        named_ns = now + 1000000000ull;
        // the flag prefix: "MainField", inside a Divine Beast "MainFieldDungeon", a shrine's "CDungeon" (its chests and items
        // are "CDungeon_<name>_<hash>" in the game data; SAVAGEWIND_COOP_SHRINEFLAGS=0: "DungeonNNN" as the reference once had)
        const char *slash = strchr(area, '/');
        named_prefix = !strcmp(area, "MainField")                ? "MainField"
                       : !strncmp(area, "MainFieldDungeon/", 17) ? "MainFieldDungeon"
                       : share_sw("SAVAGEWIND_COOP_SHRINEFLAGS") && !strncmp(area, "CDungeon/", 9) ? "CDungeon"
                       : slash                                   ? slash + 1
                                                                 : area;
        named_now = now;
        share_walk(share_want, named_seen);
    }
    chest_mine_frame(c, now);
    chest_watch_frame(c, now);
    world_flags(now);  // (first: an item picked up turns its flag on in the same frame it reaches the pouch)
    // Pouch: what came in since the last look (only counted while an acquisition is open).
    static struct PouchCount cur[POUCH_MAX];
    int cn = pouch_read(cur);
    static struct BonusSnap weapons;  // (the same moment's weapons with their bonuses)
    if (cn >= 0) bonus_snap(&weapons);
    chest_mine_pouch(now, cur, cn);
    if (cn >= 0 && pouch_prev_n >= 0 && acq.open) {
        for (int i = 0; i < cn; i++) {
            int32_t before = 0;
            for (int j = 0; j < pouch_prev_n; j++)
                if (!strcmp(pouch_prev[j].name, cur[i].name)) before = pouch_prev[j].count;
            if (cur[i].count <= before || !strncmp(cur[i].name, "Item_Cook_", 10) || drops_owns_gain(cur[i].name, now) || castle_item_own(cur[i].name)) continue;  // (cooked food, and what was dropped: ours)
            int k = 0;
            while (k < acq.n && strcmp(acq.items[k].name, cur[i].name)) k++;
            if (k == acq.n) {
                if (acq.n == ACQ_ITEMS) continue;
                snprintf(acq.items[acq.n].name, sizeof acq.items[acq.n].name, "%s", cur[i].name);
                acq.items[acq.n++].count = 0;
            }
            acq.items[k].count += cur[i].count - before;
            bonus_note_gain(acq.items[k].name, sizeof acq.items[k].name, &weapons);
            acq.last_item_ns = now;
        }
    }
    // A chest's item reaches the pouch during its opening scene, before the chest's flag turns on (seen twice: the flag
    // came with no item after it). So during a scene (and 2 s after it) the "before" snapshot stays the one from before
    // the scene: a flag turning on at the scene's end still gets the items the scene gave. The window also stays open
    // while a scene runs (at most 40 s) and closes 1 s after the scene or the last item.
    // (FOUNDRUPEES) the wallet, diffed like the pouch. A gain with no acquisition open is kept 2 s (a quest's pay can come
    // just before its Finish flag); the first look of an acquisition takes the gain since then (or since the held "before"),
    // later looks what came on top.
    int32_t wallet = -1;
    bool wallet_ok = wallet_now(&wallet);
    if (wallet_ok && rupee_prev >= 0) {
        if (!acq.open && wallet > rupee_prev) {
            if (!rupee_buf_ns || now - rupee_buf_ns > 2000000000ull) rupee_buf_base = rupee_prev;
            rupee_buf_ns = now;
        } else if (acq.open) {
            int32_t from = rupee_prev;
            if (!acq.rupee_seen && rupee_buf_ns && now - rupee_buf_ns <= 2000000000ull && rupee_buf_base >= 0 && rupee_buf_base < from)
                from = rupee_buf_base;
            if (!acq.rupee_seen) rupee_buf_ns = 0;
            acq.rupee_seen = true;
            if (wallet > from && wallet - from <= 99999) {
                acq.rupees += wallet - from;
                acq.last_item_ns = now;
                LOG("[coop] share: %s: our wallet +%d (%d -> %d): shared with it\n", acq.w.flag, (int)(wallet - from), (int)from,
                    (int)wallet);
            }
        }
    }
    static uint64_t event_end_ns;
    if (framepace_in_event()) event_end_ns = now;
    bool scene_recent = now - event_end_ns < 2000000000ull;
    if (cn >= 0 && (acq.open || !scene_recent || pouch_prev_n < 0))
        memcpy(pouch_prev, cur, sizeof *cur * (size_t)cn), pouch_prev_n = cn, bonus_prev = weapons;
    if (!wallet_ok) rupee_prev = -1;
    else if (acq.open || !scene_recent || rupee_prev < 0 || wallet < rupee_prev) rupee_prev = wallet;  // (less: spent)
    {  // (SMALLKEY) our map's key count, diffed like the wallet (a chest's key comes in its opening scene)
        int32_t keys = -1;
        bool keys_ok = smallkey_call(c, 0, &keys);
        if (keys_pend > 0 && keys_ok && keys_prev >= 0 && keys > keys_prev) {  // (a partner's, not ours)
            int32_t theirs = keys - keys_prev < keys_pend ? keys - keys_prev : keys_pend;
            keys_prev += theirs, keys_pend -= theirs;
        }
        if (!keys_ok || (now > keys_pend_ns && now - keys_pend_ns > 5000000000ull)) keys_pend = 0;
        if (keys_ok && keys_prev >= 0 && acq.open && keys > keys_prev && keys - keys_prev <= 9) {
            acq.keys += keys - keys_prev;
            acq.last_item_ns = now;
            LOG("[coop] share: %s: our small keys +%d (%d -> %d): shared with it\n", acq.w.flag, (int)(keys - keys_prev),
                (int)keys_prev, (int)keys);
        }
        if (!keys_ok) keys_prev = -1;
        else if (acq.open || !scene_recent || keys_prev < 0 || keys < keys_prev) keys_prev = keys;  // (less: used)
    }
    bool quiet = now - event_end_ns > ACQ_SETTLE_NS;
    if (acq.open && acq.early && acq.last_item_ns && now - acq.last_item_ns >= 200000000ull)
        acq_send();  // (our chest's item: at the pop-up, not after the scene)
    else if (acq.open && quiet &&
             (now - acq.opened_ns > ACQ_WAIT_NS || (acq.last_item_ns && now - acq.last_item_ns > ACQ_SETTLE_NS)))
        acq_send();
    else if (acq.open && now - acq.opened_ns > 40000000000ull)
        acq_send();
    static int log_on = -1;
    if (log_on < 0) log_on = getenv("LARECOMP_COOP_SHARELOG") && *getenv("LARECOMP_COOP_SHARELOG") != '0';
    if (log_on && now >= log_ns) {
        log_ns = now + 10000000000ull;
        LOG("[coop] share: %s, %d named flags, %d bool flags watched, pouch %d kinds, acq %s, panel queue %d, radius %.0f m\n",
            area, named_n, flag_n, pouch_prev_n, acq.open ? acq.w.flag : "none", getdemo_n, share_radius());
    }
}
