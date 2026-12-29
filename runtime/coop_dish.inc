// Part of runtime/coop.c (included there, same translation unit): giving a cooked dish to another player.
// Ported from SavageWind-Coop (github.com/Jaumjvrs/SavageWind-Coop, MIT, Copyright (c) 2026 Revivedx and the Savage Wind
// Recomp contributors): runtime/coop/dishgive.inc and dishinv.inc (COOP_EV_DISH 35 / COOP_EV_DISH_RESULT 36, protocol 97,
// already in coop_net.c with their validation and the per-player sessions).
//
// A dish is one record of the pouch (cooked item: name "Item_Cook_*", hearts, effect, duration, price, level and up to five
// ingredients). The giver reads it from the pouch list, sends it to ONE player (the nearest one within 10 m in the same
// area: with more than two players the offer goes to that player only, coop_net_send_event_to), takes it out of its pouch
// (the game's own removal order) once the pause menu is closed, and offers it again every 3 s until the receiver answers.
// The receiver adds the record through the game's own cooked-item add (and checks, by reading it back, that the pouch took
// exactly that dish) and answers; a refusal (pouch full, partner too far, unknown dish) gives the dish back to the giver.
// Everything is polling and guest calls (no function hook): the same in Recompiled and Native mode.
//
// THE ITEM TABLES (what the reference read from the player's RomFS in runtime/items.c): the wire carries the ingredients as
// CRC-32s of the ActorInfo names, so both ends need the list of valid dishes and ingredients. This tree has no items.c, so
// the two lists are built into this file (the first one: the 134 "Item_Cook_*" cooked items with the CanGetPouch and
// CookResult tags in 1.x's Actor/ActorInfo.product.sbyml; the second: the 298 CanGetPouch non-cooked items of the profiles
// Item and CapturedActor: every material, monster part, critter, fish, roasted and boiled item). A dish with a name or an
// ingredient the lists do not know is neither offered nor taken: that is also the protection against a peer that sends a
// made-up name. Generated 2026-11-30 from the v1.9.0 dump's ActorInfo (tools: a 40-line Yaz0 + BYML reader).
//
// TWO WAYS TO ASK FOR A GIVE:
//  1. The pouch's own item window (dishinv, DISHINV): when the player presses A on a cooked dish in the pause inventory the
//     game opens its action window (SystemWindow_00: "Eat / Recipe / Cancel"). That layout has a fourth button, Pa_Btn_03,
//     that no item window uses: it is shown with "Give to <name>" (greyed while no player is within 10 m) and, when pressed,
//     hands that dish over. Natively Btn_03 answers like Cancel, so pressing it just closes the window; the press is seen in
//     the button's own state. POLLING ONLY, no menu hook: it needs no UI work. The label is in the game's text language.
//  2. The exported menu API (coop_dish_enabled / can_give / list / request / status below, the reference's coop_dish.h):
//     for a list in the co-op options (ui/coop_menu.mm). NOT wired here: that menu needs a "Give a dish" list with one row per
//     coop_dish_list() entry (name from the game's text), a button calling coop_dish_request(&dish) enabled by
//     coop_dish_can_give(), and a notice line from coop_dish_status(true). Nothing else in the game thread depends on it.
//
// Switches: SAVAGEWIND_COOP_DISHGIVE=0 turns all of it off, SAVAGEWIND_COOP_DISHINV=0 only the inventory window button.
//
// Not ported: the dev commands (`coop dish`, `coop dishinv`: a dump of the pouch, a give by row, a dish maker; the frame / fit /
// label tuning of the button).
//
// Integration (see the report): dish_frame_all(c) once per frame in net_frame (after share_frame) and dish_event(type, data,
// len, origin) from share_event's loop for COOP_EV_DISH / COOP_EV_DISH_RESULT; the rest resets itself (RT_ON_RESET).
#define DISH_A_RECORD_INIT 0x7000572d80ull
#define DISH_A_ADD         0x7000d92e3cull   // add the cooked actor's complete record, then save the pouch
#define DISH_A_RECYCLE     0x7000d95d0cull   // remove this exact pouch record
#define DISH_A_REBUILD     0x7000d90898ull
#define DISH_A_REINDEX     0x7000d93568ull
#define DISH_A_SAVE        0x7000d92954ull
#define DISH_A_LOCK        0x7000eaff08ull
#define DISH_A_UNLOCK      0x7000eaff18ull
#define DISH_RANGE2        100.0f
#define DISH_RESULT_NS     5000000000ull
#define DISH_RECORD_SIZE   0x228

// the notices of coop_dish_status (the reference's coop_dish.h enum, same values)
enum { DISHST_IDLE, DISHST_QUEUED, DISHST_SENDING, DISHST_SENT, DISHST_RECEIVED,
       DISHST_RETURNING, DISHST_RETURNED, DISHST_TOO_FAR, DISHST_CHANGED };

static const char *const dish_names[] = {
    "Item_Cook_A_01", "Item_Cook_A_02", "Item_Cook_A_03", "Item_Cook_A_04", "Item_Cook_A_05", "Item_Cook_A_07",
    "Item_Cook_A_08", "Item_Cook_A_09", "Item_Cook_A_10", "Item_Cook_A_11", "Item_Cook_A_12", "Item_Cook_A_13",
    "Item_Cook_A_14", "Item_Cook_B_01", "Item_Cook_B_02", "Item_Cook_B_03", "Item_Cook_B_04", "Item_Cook_B_05",
    "Item_Cook_B_06", "Item_Cook_B_11", "Item_Cook_B_12", "Item_Cook_B_13", "Item_Cook_B_14", "Item_Cook_B_15",
    "Item_Cook_B_16", "Item_Cook_B_17", "Item_Cook_B_18", "Item_Cook_B_19", "Item_Cook_B_20", "Item_Cook_B_21",
    "Item_Cook_B_22", "Item_Cook_B_23", "Item_Cook_C_01", "Item_Cook_C_02", "Item_Cook_C_05", "Item_Cook_C_06",
    "Item_Cook_C_07", "Item_Cook_C_08", "Item_Cook_C_11", "Item_Cook_C_12", "Item_Cook_C_13", "Item_Cook_C_14",
    "Item_Cook_C_15", "Item_Cook_C_16", "Item_Cook_C_17", "Item_Cook_D_01", "Item_Cook_D_02", "Item_Cook_D_03",
    "Item_Cook_D_04", "Item_Cook_D_05", "Item_Cook_D_06", "Item_Cook_D_07", "Item_Cook_D_08", "Item_Cook_D_09",
    "Item_Cook_D_10", "Item_Cook_E_01", "Item_Cook_E_02", "Item_Cook_E_03", "Item_Cook_E_04", "Item_Cook_F_01",
    "Item_Cook_F_02", "Item_Cook_F_03", "Item_Cook_F_04", "Item_Cook_G_02", "Item_Cook_G_03", "Item_Cook_G_04",
    "Item_Cook_G_05", "Item_Cook_G_06", "Item_Cook_G_07", "Item_Cook_G_08", "Item_Cook_G_09", "Item_Cook_G_10",
    "Item_Cook_G_11", "Item_Cook_G_12", "Item_Cook_G_13", "Item_Cook_G_14", "Item_Cook_G_15", "Item_Cook_G_16",
    "Item_Cook_G_17", "Item_Cook_H_01", "Item_Cook_H_02", "Item_Cook_H_03", "Item_Cook_I_01", "Item_Cook_I_02",
    "Item_Cook_I_03", "Item_Cook_I_04", "Item_Cook_I_05", "Item_Cook_I_06", "Item_Cook_I_07", "Item_Cook_I_08",
    "Item_Cook_I_09", "Item_Cook_I_10", "Item_Cook_I_11", "Item_Cook_I_12", "Item_Cook_I_13", "Item_Cook_I_14",
    "Item_Cook_I_15", "Item_Cook_I_16", "Item_Cook_I_17", "Item_Cook_J_01", "Item_Cook_J_02", "Item_Cook_J_03",
    "Item_Cook_J_04", "Item_Cook_J_05", "Item_Cook_J_06", "Item_Cook_J_07", "Item_Cook_J_08", "Item_Cook_J_09",
    "Item_Cook_K_01", "Item_Cook_K_02", "Item_Cook_K_03", "Item_Cook_K_04", "Item_Cook_K_05", "Item_Cook_K_06",
    "Item_Cook_K_07", "Item_Cook_K_08", "Item_Cook_K_09", "Item_Cook_L_01", "Item_Cook_L_02", "Item_Cook_L_03",
    "Item_Cook_L_04", "Item_Cook_L_05", "Item_Cook_M_01", "Item_Cook_N_01", "Item_Cook_N_02", "Item_Cook_N_03",
    "Item_Cook_N_04", "Item_Cook_O_01", "Item_Cook_O_02", "Item_Cook_P_01", "Item_Cook_P_02", "Item_Cook_P_03",
    "Item_Cook_P_04", "Item_Cook_P_05",
};
static const char *const dish_ingredients[] = {
    "Animal_Fish_A", "Animal_Fish_B", "Animal_Fish_C", "Animal_Fish_D", "Animal_Fish_E", "Animal_Fish_F",
    "Animal_Fish_G", "Animal_Fish_H", "Animal_Fish_I", "Animal_Fish_J", "Animal_Fish_K", "Animal_Fish_L",
    "Animal_Fish_M", "Animal_Fish_X", "Animal_Fish_Z", "Animal_Insect_A", "Animal_Insect_AA", "Animal_Insect_AB",
    "Animal_Insect_B", "Animal_Insect_C", "Animal_Insect_E", "Animal_Insect_F", "Animal_Insect_G", "Animal_Insect_H",
    "Animal_Insect_I", "Animal_Insect_K", "Animal_Insect_M", "Animal_Insect_N", "Animal_Insect_O", "Animal_Insect_P",
    "Animal_Insect_Q", "Animal_Insect_R", "Animal_Insect_S", "Animal_Insect_T", "Animal_Insect_X", "Animal_Insect_Z",
    "BeeHome", "Item_Boiled_01", "Item_ChilledFish_01", "Item_ChilledFish_02", "Item_ChilledFish_03",
    "Item_ChilledFish_04", "Item_ChilledFish_05", "Item_ChilledFish_06", "Item_ChilledFish_07", "Item_ChilledFish_08",
    "Item_ChilledFish_09", "Item_Chilled_01", "Item_Chilled_02", "Item_Chilled_03", "Item_Chilled_04",
    "Item_Chilled_05", "Item_Chilled_06", "Item_Enemy_00", "Item_Enemy_01", "Item_Enemy_02", "Item_Enemy_03",
    "Item_Enemy_04", "Item_Enemy_05", "Item_Enemy_06", "Item_Enemy_07", "Item_Enemy_08", "Item_Enemy_12",
    "Item_Enemy_13", "Item_Enemy_14", "Item_Enemy_15", "Item_Enemy_16", "Item_Enemy_17", "Item_Enemy_18",
    "Item_Enemy_19", "Item_Enemy_20", "Item_Enemy_21", "Item_Enemy_24", "Item_Enemy_25", "Item_Enemy_26",
    "Item_Enemy_27", "Item_Enemy_28", "Item_Enemy_29", "Item_Enemy_30", "Item_Enemy_31", "Item_Enemy_32",
    "Item_Enemy_33", "Item_Enemy_34", "Item_Enemy_38", "Item_Enemy_39", "Item_Enemy_40", "Item_Enemy_41",
    "Item_Enemy_42", "Item_Enemy_43", "Item_Enemy_44", "Item_Enemy_45", "Item_Enemy_46", "Item_Enemy_47",
    "Item_Enemy_48", "Item_Enemy_49", "Item_Enemy_50", "Item_Enemy_51", "Item_Enemy_52", "Item_Enemy_53",
    "Item_Enemy_54", "Item_Enemy_55", "Item_Enemy_56", "Item_Enemy_57", "Item_Enemy_Put_57", "Item_FishGet_A",
    "Item_FishGet_B", "Item_FishGet_C", "Item_FishGet_D", "Item_FishGet_E", "Item_FishGet_F", "Item_FishGet_G",
    "Item_FishGet_H", "Item_FishGet_I", "Item_FishGet_J", "Item_FishGet_K", "Item_FishGet_L", "Item_FishGet_L_00",
    "Item_FishGet_M", "Item_FishGet_X", "Item_FishGet_Z", "Item_Fruit_A", "Item_Fruit_B", "Item_Fruit_C",
    "Item_Fruit_D", "Item_Fruit_E", "Item_Fruit_E_00", "Item_Fruit_F", "Item_Fruit_G", "Item_Fruit_H", "Item_Fruit_I",
    "Item_Fruit_J", "Item_Fruit_K", "Item_Fruit_L", "Item_InsectGet_K", "Item_InsectGet_O", "Item_InsectGet_Z",
    "Item_Material_01", "Item_Material_02", "Item_Material_03", "Item_Material_04", "Item_Material_05",
    "Item_Material_05_00", "Item_Material_06", "Item_Material_07", "Item_Material_08", "Item_Meat_01", "Item_Meat_02",
    "Item_Meat_06", "Item_Meat_07", "Item_Meat_11", "Item_Meat_12", "Item_MushroomGet_D", "Item_Mushroom_A",
    "Item_Mushroom_B", "Item_Mushroom_C", "Item_Mushroom_D", "Item_Mushroom_E", "Item_Mushroom_F",
    "Item_Mushroom_F_00", "Item_Mushroom_H", "Item_Mushroom_J", "Item_Mushroom_L", "Item_Mushroom_M",
    "Item_Mushroom_N", "Item_Mushroom_N_00", "Item_Mushroom_O", "Item_Ore_A", "Item_Ore_A_00", "Item_Ore_B",
    "Item_Ore_C", "Item_Ore_D", "Item_Ore_E", "Item_Ore_F", "Item_Ore_G", "Item_Ore_H", "Item_Ore_I", "Item_Ore_J",
    "Item_PlantGet_A", "Item_PlantGet_B", "Item_PlantGet_C", "Item_PlantGet_E", "Item_PlantGet_F", "Item_PlantGet_G",
    "Item_PlantGet_H", "Item_PlantGet_I", "Item_PlantGet_J", "Item_PlantGet_L", "Item_PlantGet_M", "Item_PlantGet_O",
    "Item_PlantGet_Q", "Item_Plant_A", "Item_Plant_B", "Item_Plant_C", "Item_Plant_E", "Item_Plant_F", "Item_Plant_G",
    "Item_Plant_H", "Item_Plant_I", "Item_Plant_J", "Item_Plant_L", "Item_Plant_M", "Item_Plant_O", "Item_Plant_Q",
    "Item_RoastFish_01", "Item_RoastFish_02", "Item_RoastFish_03", "Item_RoastFish_04", "Item_RoastFish_07",
    "Item_RoastFish_09", "Item_RoastFish_11", "Item_RoastFish_13", "Item_RoastFish_15", "Item_Roast_01",
    "Item_Roast_02", "Item_Roast_03", "Item_Roast_04", "Item_Roast_05", "Item_Roast_06", "Item_Roast_07",
    "Item_Roast_08", "Item_Roast_09", "Item_Roast_10", "Item_Roast_11", "Item_Roast_12", "Item_Roast_13",
    "Item_Roast_15", "Item_Roast_16", "Item_Roast_18", "Item_Roast_19", "Item_Roast_24", "Item_Roast_27",
    "Item_Roast_28", "Item_Roast_31", "Item_Roast_32", "Item_Roast_33", "Item_Roast_36", "Item_Roast_37",
    "Item_Roast_38", "Item_Roast_39", "Item_Roast_40", "Item_Roast_41", "Item_Roast_45", "Item_Roast_46",
    "Item_Roast_48", "Item_Roast_49", "Item_Roast_50", "Item_Roast_51", "Item_Roast_52", "Item_Roast_53",
    "Obj_AncientArrow_A_01", "Obj_AncientArrow_B_01", "Obj_AncientArrow_C_01", "Obj_Armor_115_Head",
    "Obj_ArrowBundle_A_01", "Obj_ArrowBundle_A_02", "Obj_ArrowBundle_A_10", "Obj_ArrowNormal_A_01",
    "Obj_BombArrow_A_01", "Obj_BombArrow_A_02", "Obj_BombArrow_A_03", "Obj_BombArrow_A_04", "Obj_DungeonClearSeal",
    "Obj_ElectricArrow_A_01", "Obj_ElectricArrow_A_02", "Obj_ElectricArrow_A_03", "Obj_ElectricArrow_B_01",
    "Obj_FireArrow_A_01", "Obj_FireArrow_A_02", "Obj_FireArrow_A_03", "Obj_FireWoodBundle", "Obj_Head_024",
    "Obj_Head_025", "Obj_Head_026", "Obj_Head_027", "Obj_Head_028", "Obj_Head_029", "Obj_HeartUtuwa_A_01",
    "Obj_HeroSoul_Gerudo", "Obj_HeroSoul_Goron", "Obj_HeroSoul_Rito", "Obj_HeroSoul_Zora", "Obj_IceArrow_A_01",
    "Obj_IceArrow_A_02", "Obj_IceArrow_A_03", "Obj_KorokNuts", "Obj_Maracas", "Obj_Photo_Animal",
    "Obj_Photo_BossEnemy", "Obj_Photo_Enemy", "Obj_Photo_Material", "Obj_Photo_Other", "Obj_Photo_Weapon",
    "Obj_ProofBook", "Obj_ProofGiantKiller", "Obj_ProofGolemKiller", "Obj_ProofKorok", "Obj_ProofSandwormKiller",
    "Obj_StaminaUtuwa_A_01",
};
#define DISH_NAMES ((int)(sizeof dish_names / sizeof *dish_names))
#define DISH_INGREDIENTS ((int)(sizeof dish_ingredients / sizeof *dish_ingredients))
static bool dish_known(const char *name) {
    for (int i = 0; i < DISH_NAMES; i++)
        if (!strcmp(dish_names[i], name)) return true;
    return false;
}
// The ingredient names by the CRC-32 of their name (zlib's, as the wire has them); NULL: empty or unknown (or two names
// with the same CRC: then none of them, as the reference).
static uint32_t dish_ing_crc[DISH_INGREDIENTS];
static const char *dish_ingredient_name(uint32_t id) {
    if (!id) return NULL;
    if (!dish_ing_crc[0])
        for (int i = 0; i < DISH_INGREDIENTS; i++) dish_ing_crc[i] = crc_of(dish_ingredients[i]);
    const char *name = NULL;
    for (int i = 0; i < DISH_INGREDIENTS; i++)
        if (dish_ing_crc[i] == id) {
            if (name) return NULL;
            name = dish_ingredients[i];
        }
    return name;
}
static uint32_t dish_ingredient_id(const char *actor) {
    uint32_t id = crc_of(actor);
    const char *name = dish_ingredient_name(id);
    return name && !strcmp(name, actor) ? id : 0;
}

static CoopDish dish_list[COOP_DISH_MAX];  // (game thread; dish_ui_list is the copy the menu reads)
static int dish_list_n;
static CoopDish dish_ui_list[COOP_DISH_MAX];
static int dish_ui_n;
static int dish_ui_lock;  // spin lock around dish_ui_list
// (DISHINV) With more than two players a dish goes to one player: the nearest one within 10 m in our area (or the one the
// dish window named). dish_out_pid: who our outgoing dish is for; dish_in_pid: who the incoming one is from.
static CoopDishOffer dish_out, dish_in;
static int dish_out_pid = -1, dish_in_pid = -1;
static CoopDishResult dish_last_result[COOP_MAX_PLAYERS];  // per giver: our last answer (sent again for a repeat)
static bool dish_reply[COOP_MAX_PLAYERS];
static bool dish_queued, dish_returning;
static uint64_t dish_id, dish_next_send, dish_next_scan, dish_mem;
// The menu (render thread) only hands a request over (dish_req + dish_req_pending) and reads dish_can_give; the pouch and
// the transfer state stay on the game thread.
static CoopDish dish_req;
static int dish_req_pending, dish_can_give;
static uint64_t dish_notice_until;
static int dish_notice;

static void dish_status_set(int status) {
    __atomic_store_n(&dish_notice_until, plat_now_ns() + DISH_RESULT_NS, __ATOMIC_RELAXED);
    __atomic_store_n(&dish_notice, status, __ATOMIC_RELEASE);
}
static bool dish_code_ok(void) {  // (first instructions as 1.9.0 has them)
    static int ok = -1;
    if (ok < 0) {
        ok = LD32(G(DISH_A_RECORD_INIT)) == 0xd100c3ffu && LD32(G(DISH_A_ADD)) == 0xd10103ffu &&
             LD32(G(DISH_A_RECYCLE)) == 0xa9be7bfdu && LD32(G(DISH_A_REBUILD)) == 0xd102c3ffu &&
             LD32(G(DISH_A_REINDEX)) == 0x9141100au && LD32(G(DISH_A_SAVE)) == 0xd10383ffu &&
             LD32(G(DISH_A_LOCK)) == 0x91008000u && LD32(G(DISH_A_UNLOCK)) == 0x91008000u;
        if (!ok) LOG("[coop] dishgive: 1.9.0's code differs at the pouch functions: dish giving off\n");
    }
    return ok > 0;
}

// ---- the menu API (any thread; the reference's coop_dish.h)
bool coop_dish_enabled(void);
bool coop_dish_can_give(void);
int coop_dish_list(CoopDish out[COOP_DISH_MAX]);
bool coop_dish_request(const CoopDish *dish);
int coop_dish_status(bool recent_only);
int coop_dish_status(bool recent_only) {
    int status = __atomic_load_n(&dish_notice, __ATOMIC_ACQUIRE);
    if (recent_only && status >= DISHST_SENT && status != DISHST_RETURNING &&
        plat_now_ns() >= __atomic_load_n(&dish_notice_until, __ATOMIC_RELAXED))
        return DISHST_IDLE;
    return status;
}
bool coop_dish_enabled(void) {
    static int on = -1;
    return cop_on("SAVAGEWIND_COOP_DISHGIVE", &on) && code_matches() && dish_code_ok();
}
bool coop_dish_can_give(void) {
    return coop_dish_enabled() && __atomic_load_n(&dish_can_give, __ATOMIC_ACQUIRE) &&
           !__atomic_load_n(&dish_req_pending, __ATOMIC_ACQUIRE);
}
int coop_dish_list(CoopDish out[COOP_DISH_MAX]) {
    if (!coop_dish_enabled()) return 0;
    while (__atomic_exchange_n(&dish_ui_lock, 1, __ATOMIC_ACQUIRE)) {}
    int n = dish_ui_n;
    memcpy(out, dish_ui_list, (size_t)n * sizeof *out);
    __atomic_store_n(&dish_ui_lock, 0, __ATOMIC_RELEASE);
    return n;
}
bool coop_dish_request(const CoopDish *dish) {
    if (!coop_dish_can_give()) return false;
    dish_req = *dish;
    __atomic_store_n(&dish_req_pending, 1, __ATOMIC_RELEASE);
    dish_status_set(DISHST_QUEUED);
    return true;
}

// Player pid's distance squared from us (1e30: no fresh state, not in the world); *same: it and we are in `area`.
static float dish_dist2(int pid, uint32_t area, bool *same) {
    CoopState st;
    double age;
    uint64_t pi = story_pinfo();
    *same = false;
    if (pid < 0 || pid >= COOP_MAX_PLAYERS || pid == coop_net_my_id() || !story_world() || !pi) return 1e30f;
    coop_net_view(pid);
    bool ok = coop_net_get_remote(&st, &age);
    coop_net_view(-1);
    if (!ok || age >= 3.0 || !(st.flags & COOP_FLAG_IN_WORLD)) return 1e30f;
    float me[3];
    memcpy(me, (const void *)(uintptr_t)(pi + PINFO_POS), 12);
    *same = area && st.area == area && local_area() == area;
    return coop_magbeam_dist2(me, st.pos);
}
// Player pid is within 10 m of us, both in `area` (the offer's), and linked to us for dishes.
static bool dish_player_near(int pid, uint32_t area) {
    bool same;
    uint64_t a, b;
    return coop_net_dish_session(pid, &a, &b) && dish_dist2(pid, area, &same) <= DISH_RANGE2 && same;
}
// The nearest other player a dish can go to now (within 10 m, our area); -1: none. any: the nearest linked player at any
// distance instead (only for a label: who the button would name).
static int dish_nearest(uint32_t area, bool any) {
    int best = -1;
    float bd = 1e30f;
    uint32_t w = coop_net_world_players(3.0);
    for (int pid = 0; pid < COOP_MAX_PLAYERS; pid++) {
        uint64_t a, b;
        bool same;
        if (!(w & (1u << pid)) || !coop_net_dish_session(pid, &a, &b)) continue;
        float d2 = dish_dist2(pid, area, &same);
        if (!any && (!same || d2 > DISH_RANGE2)) continue;
        if (d2 < bd || best < 0) bd = d2, best = pid;
    }
    return best;
}

// (game thread) A request from the menu or the window becomes the outgoing offer (dish_queued: taken out of our pouch
// once the game runs). pid: the player it is for (-1: the nearest one within 10 m).
static bool dish_start(const CoopDish *dish, int pid) {
    if (dish_out.id || !coop_dish_enabled()) return false;
    CoopDishOffer o = {.area = local_area(), .dish = *dish};
    int me = coop_net_my_id();
    if (pid < 0) pid = dish_nearest(o.area, false);
    if (me < 0 || pid < 0 || !dish_player_near(pid, o.area) || !coop_net_dish_session(pid, &o.from, &o.to)) return false;
    o.from_pid = (uint8_t)me, o.to_pid = (uint8_t)pid;
    o.id = dish_id + 1;
    if (!coop_dish_offer_ok(&o)) return false;
    dish_id++;
    dish_out = o;
    dish_out_pid = pid;
    dish_queued = true;
    dish_status_set(DISHST_QUEUED);
    char who[COOP_NAME_LEN] = "";
    coop_net_player_name(pid, who, sizeof who);
    LOG("[coop] dishgive: %s for player %d \"%s\"\n", dish->name, pid, who);
    return true;
}

static void dish_call(Cpu *cpu, uint64_t fn, uint64_t x0, uint64_t x1) {
    // (never a copy of the Cpu: Native mode keeps the address it was given for this thread's next calls)
    Cpu saved = *cpu;
    cpu->x[0] = x0, cpu->x[1] = x1;
    guest_call(cpu, G(fn));
    *cpu = saved;
}

// (coop_bonus.inc) A pouch entry's durability written as the game does it: under the pouch's lock, then the pouch saved
static bool pouch_life_set(Cpu *c, uint64_t item, int32_t life) {
    uint64_t mgr = LD64(G(A_POUCH_MGR));
    if (!in_window(mgr) || !dish_code_ok()) return false;
    dish_call(c, DISH_A_LOCK, mgr + 0x28, 0);
    ST32(item + 0x20, (uint32_t)life);
    dish_call(c, DISH_A_SAVE, mgr, mgr + 0x68);
    dish_call(c, DISH_A_UNLOCK, mgr + 0x28, 0);
    return true;
}
static bool dish_read(uint64_t item, CoopDish *out) {
    if (!in_window(item) || !in_window(item + 0xa8) || LD32(item + 0x18) != 8 || !LD8(item + 0x25) || LD32(item + 0x20) != 1)
        return false;
    uint64_t name = LD64(item + 0x30);
    const char *text = (const char *)(uintptr_t)name;
    if (!in_window(name) || !in_window(name + sizeof out->name) || strncmp(text, "Item_Cook_", 10) ||
        strnlen(text, sizeof out->name) == sizeof out->name)
        return false;
    *out = (CoopDish){0};
    snprintf(out->name, sizeof out->name, "%s", text);
    out->hearts = (int32_t)LD32(item + 0x80), out->seconds = (int32_t)LD32(item + 0x84);
    out->price = (int32_t)LD32(item + 0x88), out->level = cop_f(item + 0x90);
    float effect = cop_f(item + 0x8c);
    if (!isfinite(effect) || effect < -1 || effect > 32 || effect != truncf(effect)) return false;
    out->effect = (int32_t)effect;
    if (LD32(item + 0x98) != COOP_DISH_INGREDIENTS) return false;
    uint64_t ingredients = LD64(item + 0xa0);
    if (!in_window(ingredients) || !in_window(ingredients + 8 * COOP_DISH_INGREDIENTS)) return false;
    for (int i = 0; i < COOP_DISH_INGREDIENTS; i++) {
        uint64_t slot = LD64(ingredients + 8 * i);
        if (!in_window(slot) || !in_window(slot + 0x10)) return false;
        uint64_t str = LD64(slot + 8);
        if (!in_window(str) || !in_window(str + 64)) return false;
        const char *actor = (const char *)(uintptr_t)str;
        if (*actor && (strnlen(actor, 64) == 64 || !(out->ingredient[i] = dish_ingredient_id(actor)))) return false;
    }
    return true;
}

// Pouch list, including multiple distinct meals made from the same recipe. wanted: the one record equal to it (*found), else
// the list of known dishes (dish_list; the count).
static int dish_scan(uint64_t mgr, const CoopDish *wanted, uint64_t *found) {
    uint64_t head = mgr + 0x68;
    int count = 0;
    uint64_t node = LD64(head + 8);
    for (int step = 0; step < 420 && in_window(node) && node != head && count < COOP_DISH_MAX; step++, node = LD64(node + 8)) {
        CoopDish dish;
        uint64_t item = node - (int32_t)LD32(head + 0x14);
        if (!dish_read(item, &dish)) continue;
        if (wanted) {
            if (!memcmp(&dish, wanted, sizeof dish)) {
                *found = item;
                break;
            }
        } else if (dish_known(dish.name)) {
            CoopDishOffer check = {.from = 1, .to = 2, .id = 1, .area = 1, .to_pid = 1, .dish = dish};
            if (coop_dish_offer_ok(&check)) dish_list[count] = dish;
            else continue;
        } else continue;
        count++;
    }
    return count;
}

static void dish_recycle(Cpu *c, uint64_t mgr, uint64_t item) {
    if (LD64(mgr + 0x444f0) == item) ST64(mgr + 0x444f0, 0);
    if (LD64(mgr + 0x44488) == item) ST64(mgr + 0x44488, 0);
    dish_call(c, DISH_A_RECYCLE, mgr + 0x68, item);  // (the game's own removal order, FUN_7100d97f68)
    dish_call(c, DISH_A_REBUILD, mgr, mgr + 0x68);
    dish_call(c, DISH_A_REINDEX, mgr, 0);
    dish_call(c, DISH_A_SAVE, mgr, mgr + 0x68);
}
static bool dish_remove(Cpu *c, uint64_t mgr, const CoopDish *dish) {
    uint64_t item = 0;
    dish_call(c, DISH_A_LOCK, mgr + 0x28, 0);
    dish_scan(mgr, dish, &item);
    if (item) dish_recycle(c, mgr, item);
    dish_call(c, DISH_A_UNLOCK, mgr + 0x28, 0);
    return item != 0;
}

// The same dish, ingredients in any order (the game's cook data setter FUN_7100d92f34 sorts them; a dish read from a pouch
// is sorted already, so a given dish comes out identical).
static bool dish_same(const CoopDish *a, const CoopDish *b) {
    CoopDish x = *a, y = *b;
    memset(x.ingredient, 0, sizeof x.ingredient), memset(y.ingredient, 0, sizeof y.ingredient);
    if (memcmp(&x, &y, sizeof x)) return false;
    bool used[COOP_DISH_INGREDIENTS] = {0};
    for (int i = 0; i < COOP_DISH_INGREDIENTS; i++) {
        int j = 0;
        while (j < COOP_DISH_INGREDIENTS && (used[j] || b->ingredient[j] != a->ingredient[i])) j++;
        if (j == COOP_DISH_INGREDIENTS) return false;
        used[j] = true;
    }
    return true;
}

static bool dish_add(Cpu *c, uint64_t mgr, const CoopDish *dish) {
    if (!dish_known(dish->name)) return false;
    const char *names[COOP_DISH_INGREDIENTS];
    for (int i = 0; i < COOP_DISH_INGREDIENTS; i++) {
        names[i] = dish_ingredient_name(dish->ingredient[i]);
        if (dish->ingredient[i] && !names[i]) return false;
    }
    if (!dish_mem) dish_mem = (uint64_t)(uintptr_t)hle_alloc(DISH_RECORD_SIZE);
    if (!dish_mem) return false;
    memset((void *)(uintptr_t)dish_mem, 0, DISH_RECORD_SIZE);
    dish_call(c, DISH_A_RECORD_INIT, dish_mem, 0);
    uint64_t nm = LD64(dish_mem + 8);
    if (!in_window(nm) || !in_window(nm + 64)) return false;
    memcpy((void *)(uintptr_t)nm, dish->name, strlen(dish->name) + 1);
    for (int i = 0; i < COOP_DISH_INGREDIENTS; i++) {
        uint64_t str = LD64(dish_mem + 8 + 0x58 * (i + 1));
        if (names[i] && in_window(str) && in_window(str + 64)) memcpy((void *)(uintptr_t)str, names[i], strlen(names[i]) + 1);
    }
    float hearts = (float)dish->hearts;
    memcpy((void *)(uintptr_t)(dish_mem + 0x210), &hearts, sizeof hearts);
    ST32(dish_mem + 0x214, dish->seconds);
    ST32(dish_mem + 0x218, dish->price);
    ST32(dish_mem + 0x21c, dish->effect);
    memcpy((void *)(uintptr_t)(dish_mem + 0x220), &dish->level, sizeof dish->level);
    dish_call(c, DISH_A_LOCK, mgr + 0x28, 0);
    // The native cook setter uses the last-added pointer. Clear it first so a full pouch can never overwrite an older dish.
    // The native mutex is recursive.
    uint64_t previous = LD64(mgr + 0x44488);
    ST64(mgr + 0x44488, 0);
    dish_call(c, DISH_A_ADD, mgr, dish_mem);
    uint64_t added = LD64(mgr + 0x44488);
    CoopDish readback;
    bool ok = dish_read(added, &readback) && dish_same(dish, &readback);
    if (!ok) {
        if (added && in_window(added)) dish_recycle(c, mgr, added);
        ST64(mgr + 0x44488, previous);
        dish_call(c, DISH_A_REBUILD, mgr, mgr + 0x68);
    }
    dish_call(c, DISH_A_UNLOCK, mgr + 0x28, 0);
    return ok;
}

// origin: the player it comes from (the network checked its session and that it is meant for us).
static void dish_event(uint16_t type, const uint8_t *data, int len, int origin) {
    if (type != COOP_EV_DISH && type != COOP_EV_DISH_RESULT) return;
    uint64_t us, them;
    int me = coop_net_my_id();
    if (origin < 0 || origin >= COOP_MAX_PLAYERS || !coop_dish_enabled() || !coop_net_dish_session(origin, &us, &them)) return;
    if (type == COOP_EV_DISH && len == (int)sizeof(CoopDishOffer)) {
        CoopDishOffer offer;
        memcpy(&offer, data, sizeof offer);
        if (offer.to != us || offer.to_pid != me || offer.from_pid != origin || (them && offer.from != them) ||
            !coop_dish_offer_ok(&offer))
            return;
        CoopDishResult *last = &dish_last_result[origin];
        if (last->id && last->to == offer.from) {
            if (offer.id == last->id) dish_reply[origin] = true;
            if (offer.id <= last->id) return;
        }
        // (one at a time: another giver's offer comes again in 3 s)
        if (!dish_in.id || (dish_in_pid == origin && dish_in.from != offer.from)) dish_in = offer, dish_in_pid = origin;
    } else if (type == COOP_EV_DISH_RESULT && len == (int)sizeof(CoopDishResult)) {
        CoopDishResult result;
        memcpy(&result, data, sizeof result);
        if (!dish_out.id || dish_queued || origin != dish_out_pid || result.id != dish_out.id ||
            result.to != dish_out.from || result.to != us || result.to_pid != me || result.from_pid != origin ||
            (dish_out.to && result.from != dish_out.to) || (them && result.from != them) || !coop_dish_result_ok(&result))
            return;
        LOG("[coop] dishgive: partner %s %s (player %d)\n", result.accepted ? "took" : "refused", dish_out.dish.name, origin);
        if (result.accepted) {
            dish_out.id = 0;
            dish_status_set(DISHST_SENT);
        } else {
            dish_returning = true;
            dish_status_set(DISHST_RETURNING);
        }
    }
}

static void dish_frame(Cpu *c) {
    if (!story_world() || !coop_dish_enabled()) {
        dish_list_n = 0;
        __atomic_store_n(&dish_can_give, 0, __ATOMIC_RELEASE);
        return;
    }
    uint64_t now = plat_now_ns(), mgr = LD64(G(A_POUCH_MGR));
    if (!in_window(mgr) || !in_window(mgr + 0x44800)) return;
    bool can_change_pouch = !share_paused() && !load_on && !framepace_in_event();
    if (now >= dish_next_scan) {
        dish_call(c, DISH_A_LOCK, mgr + 0x28, 0);
        dish_list_n = dish_scan(mgr, NULL, NULL);
        dish_call(c, DISH_A_UNLOCK, mgr + 0x28, 0);
        dish_next_scan = now + 500000000ull;
        while (__atomic_exchange_n(&dish_ui_lock, 1, __ATOMIC_ACQUIRE)) {}
        memcpy(dish_ui_list, dish_list, (size_t)dish_list_n * sizeof *dish_list);
        dish_ui_n = dish_list_n;
        __atomic_store_n(&dish_ui_lock, 0, __ATOMIC_RELEASE);
    }
    if (__atomic_load_n(&dish_req_pending, __ATOMIC_ACQUIRE)) {
        CoopDish want = dish_req;
        __atomic_store_n(&dish_req_pending, 0, __ATOMIC_RELEASE);
        if (!dish_start(&want, -1)) dish_status_set(dish_out.id ? DISHST_SENDING : DISHST_TOO_FAR);
    }
    __atomic_store_n(&dish_can_give, !dish_out.id && dish_nearest(local_area(), false) >= 0, __ATOMIC_RELEASE);

    int me = coop_net_my_id();
    uint64_t us, them;
    if (dish_in.id) {
        int g = dish_in_pid;
        if (g < 0 || !coop_net_dish_session(g, &us, &them) || dish_in.to != us || (them && dish_in.from != them)) {
            dish_in.id = 0;  // (that player left, or a new session: the giver offers again)
        } else {
            bool allowed = dish_player_near(g, dish_in.area);
            if (!allowed || can_change_pouch) {
                bool accepted = allowed && dish_add(c, mgr, &dish_in.dish);
                dish_last_result[g] = (CoopDishResult){.from = us, .to = dish_in.from, .id = dish_in.id,
                                                       .accepted = accepted, .from_pid = (uint8_t)me, .to_pid = (uint8_t)g};
                dish_reply[g] = true;
                dish_in.id = 0;
                if (accepted) {
                    dish_next_scan = 0;
                    dish_status_set(DISHST_RECEIVED);
                }
                LOG("[coop] dishgive: %s %s (from player %d)\n", accepted ? "received" : "declined", dish_in.dish.name, g);
            }
        }
    }
    for (int g = 0; g < COOP_MAX_PLAYERS; g++)
        if (dish_reply[g] && coop_net_send_event_to(g, COOP_EV_DISH_RESULT, &dish_last_result[g], sizeof dish_last_result[g]))
            dish_reply[g] = false;
    static uint64_t dish_bad_ns;
    static uint32_t dish_loads;
    if (dish_loads != load_count) {  // (another save: it has its own dishes)
        dish_loads = load_count;
        if (dish_out.id) LOG("[coop] dishgive: a save was loaded: %s is no longer being given\n", dish_out.dish.name);
        dish_out.id = 0, dish_queued = dish_returning = false, dish_bad_ns = 0;
    }
    if (!dish_out.id) { dish_bad_ns = 0; return; }
    int g = dish_out_pid;
    bool same_peer = g >= 0 && coop_net_dish_session(g, &us, &them) && dish_out.from == us &&
                     (!dish_out.to || !them || dish_out.to == them);
    // (that player is gone with our dish on its way: back in the pouch after 10 s more)
    bool heard = same_peer && (coop_net_players(5.0) >> g & 1);
    if (heard || dish_queued || dish_returning) dish_bad_ns = 0;
    else if (!dish_bad_ns) dish_bad_ns = now;
    else if (now - dish_bad_ns > 10000000000ull) dish_returning = true, dish_bad_ns = 0;
    if (dish_queued && can_change_pouch) {
        dish_queued = false;
        if (!same_peer || !dish_player_near(g, dish_out.area)) {
            dish_out.id = 0;
            dish_status_set(DISHST_TOO_FAR);
            return;
        }
        if (!dish_remove(c, mgr, &dish_out.dish)) {
            dish_out.id = 0;
            dish_status_set(DISHST_CHANGED);
            return;
        }
        LOG("[coop] dishgive: removed %s to give\n", dish_out.dish.name);
        dish_next_scan = dish_next_send = 0;
        dish_status_set(DISHST_SENDING);
    }
    if (dish_returning) {
        if (can_change_pouch && dish_add(c, mgr, &dish_out.dish)) {
            LOG("[coop] dishgive: %s back in our pouch\n", dish_out.dish.name);
            dish_out.id = 0, dish_returning = false, dish_next_scan = 0;
            dish_status_set(DISHST_RETURNED);
        }
    } else if (!dish_queued && same_peer && now >= dish_next_send &&
               coop_net_send_event_to(g, COOP_EV_DISH, &dish_out, sizeof dish_out)) {
        // The reliable link retries packets. Re-offer the same id as well so a link queue reset can recover while the two
        // session identities survive.
        dish_next_send = now + 3000000000ull;
    }
}

// ---- the pouch's own dish window: a fourth button (dishinv)
// Facts (the reference's, Ghidra + live 2026-11-21, 1.9.0):
// - UI screen manager: LD64(LD64(0x7001d66d58)); +0x28 screen count, +0x30 array; slot 57 (+0x1c8) = SystemWindow_00
//   (vtable 0x7001cfffe0), created on demand.
// - Its open(type, item) (FUN_7100e590ac): +0x36c8 type (2/3 = pouch item), +0x36d0 the pouch record, +0x36d8 1 = the
//   3-button dish window (Type anim frame 6) / 0 = 2 buttons (RoastItem).
// - +0x3628 "Type" anim (vfunc 0xc0(float frame): which buttons the layout shows), +0x3688 Pa_Btn_03 parts, +0x3690.. buttons
//   C, L, R, 00, 01, 02, 03 (ids 0x59..0x5f, +0x44). Button +0x3a flags: 0x10 shown (vfunc 0x60(bool)); +0x38 state (3 cursor
//   on it, 4 pressed); vfunc 0x120(bool) greys it (a greyed button's press is ignored by the window). +0x36d9 / +0x36da: A / B
//   pressed in this window.
// - Text: FUN_7100f61770(parts, "T_Btn_00", {u16 *text, u32 length}, 1, 0).
#define DINV_A_UI_SCREENS      0x7001d66d58ull
#define DINV_VT_SYSWIN         0x7001cfffe0ull
#define DINV_A_PARTS_TEXT      0x7000f61770ull
#define DINV_SW_SLOT           0x1c8
#define DINV_SW_ANIM           0x3628
#define DINV_SW_PARTS_BTN03    0x3688
#define DINV_SW_BTN(i)         (0x3690 + 8 * (i))  // i: id - 0x59
#define DINV_SW_TYPE           0x36c8
#define DINV_SW_ITEM           0x36d0
#define DINV_SW_THREE          0x36d8
#define DINV_SW_B_PRESSED      0x36da
#define DINV_BTN_FLAGS         0x3a
#define DINV_BTN_SHOWN         0x10
#define DINV_BTN_GIVE          6  // Btn_03 (id 0x5f)
#define DINV_FIT               205  // (width units)
#define DINV_MAX_UNITS         22   // the button shows at most 22 UTF-16 units (longer text is cut and drawn off-centre)
#define DINV_FRAME3            7.0f // the Type anim frame of 4 buttons (live 2026-11-21)
static bool dishinv_on(void) {
    static int on = -1;
    return cop_on("SAVAGEWIND_COOP_DISHINV", &on) && coop_dish_enabled();
}
static struct {
    uint64_t scr, item;
    int pid;  // the player this window's button gives to (fixed when the window opens; -1: nobody close then)
    CoopDish dish;
    bool ours, near, chosen;  // chosen: our give was picked in this window (leave the button alone from then on)
    uint8_t state;            // our button's state byte last frame
} dinv;
static uint64_t dinv_text, dinv_msg, dinv_label;

static uint64_t dinv_screen(void) {
    uint64_t g = LD64(G(DINV_A_UI_SCREENS));
    if (!in_window(g)) return 0;
    uint64_t mgr = LD64(g);
    if (!in_window(mgr) || LD32(mgr + 0x28) <= DINV_SW_SLOT / 8) return 0;
    uint64_t arr = LD64(mgr + 0x30);
    if (!in_window(arr) || !in_window(arr + DINV_SW_SLOT + 8)) return 0;
    uint64_t scr = LD64(arr + DINV_SW_SLOT);
    if (!in_window(scr) || !in_window(scr + 0x3700) || LD64(scr) != G(DINV_VT_SYSWIN)) return 0;
    for (int i = 0; i < 7; i++)
        if (!in_window(LD64(scr + DINV_SW_BTN(i)))) return 0;
    if (!in_window(LD64(scr + DINV_SW_ANIM)) || !in_window(LD64(scr + DINV_SW_PARTS_BTN03))) return 0;
    return scr;
}
static void dinv_vcall(Cpu *c, uint64_t obj, uint32_t slot, uint64_t x1, float s0, bool fl) {
    uint64_t vt = LD64(obj);
    if (!in_window(vt) || !in_window(vt + slot + 8)) return;
    uint64_t fn = LD64(vt + slot);
    if (!in_window(fn)) return;
    Cpu saved = *c;
    c->x[0] = obj, c->x[1] = x1;
    if (fl) {
        memset(&c->v[0], 0, 16);
        memcpy(&c->v[0], &s0, 4);
    }
    guest_call(c, fn);
    *c = saved;
}

// Rough width of UTF-8 text in the game's proportional font (10 = an average lower-case letter).
static int dinv_char_units(uint32_t ch) {
    if (ch < 0x80 && strchr(" .,;:'!|", (int)ch)) return 5;
    if (ch == 'i' || ch == 'l' || ch == 'j' || ch == 't' || ch == 'f' || ch == 'r' || ch == 'I' || ch == 0xed || ch == 0xcd)
        return 6;  // (also í Í)
    if (ch == 'm' || ch == 'w' || ch == 'M' || ch == 'W') return 15;
    if ((ch >= 'A' && ch <= 'Z') || (ch >= 0xc0 && ch <= 0xde)) return 12;  // (upper case, also À..Þ)
    return 10;
}
static int dinv_u16(const char *s) {  // UTF-16 code units of UTF-8 text
    int u = 0;
    while (*s) {
        uint32_t ch = '?';
        int n = coop_utf8_char(s, (int)strnlen(s, 4), &ch);
        s += n ? n : 1;
        u += ch > 0xffff ? 2 : 1;
    }
    return u;
}
static int dinv_units(const char *s) {
    int u = 0;
    while (*s) {
        uint32_t ch = '?';
        int n = coop_utf8_char(s, (int)strnlen(s, 4), &ch);
        s += n ? n : 1;
        u += dinv_char_units(ch);
    }
    return u;
}
#define DINV_ELLIPSIS "\xe2\x80\xa6"  // U+2026
#define DINV_ELLIPSIS_UNITS 10
// "Give to " in the game's text language (runtime/settings.c); the name follows it
static const char *dinv_give_to(void) {
    static const struct { const char *lang, *text; } t[] = {
        {"pt", "Dar a "}, {"es", "Dar a "}, {"fr", "Donner à "}, {"de", "Geben an "}, {"it", "Dai a "}, {"nl", "Geef aan "},
        {"ru", "Дать: "}, {"ja", "わたす: "}, {"ko", "주기: "}, {"zh-Hans", "送给 "}, {"zh-Hant", "送給 "}};
    const char *l = settings_language();
    for (size_t i = 0; l && i < sizeof t / sizeof t[0]; i++)
        if (!strncmp(l, t[i].lang, strlen(t[i].lang))) return t[i].text;
    return "Give to ";
}
// "Give to <name>" for player pid; "Give to P2" while no name is known. A long name is cut at a character boundary
// with an ellipsis so the label fits the button: at most DINV_FIT width units and DINV_MAX_UNITS characters.
static void dinv_label_text(int pid, char *out, size_t cap) {
    char name[COOP_NAME_LEN] = "";
    if (pid >= 0 && !coop_net_player_name(pid, name, sizeof name)) name[0] = 0;
    if (!*name) snprintf(name, sizeof name, "P%d", pid >= 0 ? pid + 1 : 2);
    const char *pre = dinv_give_to();
    int budget = DINV_FIT - dinv_units(pre), room = DINV_MAX_UNITS - dinv_u16(pre);
    if (dinv_units(name) <= budget && dinv_u16(name) <= room) {
        snprintf(out, cap, "%s%s", pre, name);
        return;
    }
    budget -= DINV_ELLIPSIS_UNITS, room -= 1;
    char cut[COOP_NAME_LEN] = "";
    int k = 0, u = 0, w = 0;
    for (const char *p = name; *p;) {
        uint32_t ch = '?';
        int n = coop_utf8_char(p, (int)strnlen(p, 4), &ch);
        if (!n) break;
        int cw = ch > 0xffff ? 2 : 1;
        if (u + dinv_char_units(ch) > budget || w + cw > room) break;
        memcpy(cut + k, p, (size_t)n), k += n, u += dinv_char_units(ch), w += cw, p += n;
    }
    while (k && cut[k - 1] == ' ') k--;
    cut[k] = 0;
    snprintf(out, cap, "%s%s" DINV_ELLIPSIS, pre, cut);
}
static void dinv_set_text(Cpu *c, uint64_t parts, const char *utf8) {
    if (!dinv_text) dinv_text = (uint64_t)(uintptr_t)hle_alloc(128);
    if (!dinv_msg) dinv_msg = (uint64_t)(uintptr_t)hle_alloc(16);
    if (!dinv_label) {
        dinv_label = (uint64_t)(uintptr_t)hle_alloc(16);
        if (dinv_label) memcpy((void *)(uintptr_t)dinv_label, "T_Btn_00", 9);
    }
    if (!dinv_text || !dinv_msg || !dinv_label) return;
    uint16_t *w = (uint16_t *)(uintptr_t)dinv_text;  // (UTF-8 -> UTF-16; 128 bytes: up to 62 code units + NUL)
    int n = 0;
    for (const char *s = utf8; *s && n < 60;) {
        uint32_t ch = '?';
        int k = coop_utf8_char(s, (int)strnlen(s, 4), &ch);
        s += k ? k : 1;
        if (ch >= 0x10000) {
            ch -= 0x10000;
            w[n++] = (uint16_t)(0xd800 + (ch >> 10)), w[n++] = (uint16_t)(0xdc00 + (ch & 0x3ff));
        } else w[n++] = (uint16_t)ch;
    }
    w[n] = 0;
    ST64(dinv_msg, dinv_text);
    ST32(dinv_msg + 8, (uint32_t)n);
    Cpu saved = *c;
    c->x[0] = parts, c->x[1] = dinv_label, c->x[2] = dinv_msg, c->x[3] = 1, c->x[4] = 0;
    guest_call(c, G(DINV_A_PARTS_TEXT));
    *c = saved;
}
static bool dinv_near_now(void) {
    return !dish_out.id && dinv.pid >= 0 && dish_player_near(dinv.pid, local_area());
}
// The window was (re)built for a dish: add our button.
static void dinv_augment(Cpu *c, uint64_t scr) {
    char label[96];
    uint64_t give = LD64(scr + DINV_SW_BTN(DINV_BTN_GIVE));
    dinv_vcall(c, LD64(scr + DINV_SW_ANIM), 0xc0, 0, DINV_FRAME3, true);
    dinv_vcall(c, give, 0x60, 1, 0, false);
    // (more than two players) the nearest one within 10 m, fixed for this window; nobody close: the button names the nearest
    // one at any distance, greyed
    uint32_t here = local_area();
    dinv.pid = dish_nearest(here, false);
    int named = dinv.pid >= 0 ? dinv.pid : dish_nearest(here, true);
    dinv_label_text(named, label, sizeof label);
    dinv_set_text(c, LD64(scr + DINV_SW_PARTS_BTN03), label);
    dinv.near = dinv_near_now();
    dinv_vcall(c, give, 0x120, !dinv.near, 0, false);
    LOG("[coop] dishinv: window for %s: \"%s\" added (%s, player %d)\n", dinv.dish.name, label,
        dinv.near ? "partner close" : "greyed: partner not close", named);
}
static void dishinv_frame(Cpu *c) {
    if (!dishinv_on() || !story_world()) {
        dinv.scr = 0;
        return;
    }
    uint64_t scr = dinv_screen();
    if (!scr) {
        dinv.scr = 0;
        return;
    }
    int type = (int)LD32(scr + DINV_SW_TYPE);
    uint64_t item = LD64(scr + DINV_SW_ITEM), give = LD64(scr + DINV_SW_BTN(DINV_BTN_GIVE));
    uint16_t gflags = LD16(give + DINV_BTN_FLAGS);
    // A new window: every item window hides Btn_03 when it is built, so a hidden Btn_03 on a dish window means the game
    // just (re)built it.
    if ((type == 2 || type == 3) && in_window(item) && !(gflags & DINV_BTN_SHOWN)) {
        CoopDish d;
        dinv.scr = scr, dinv.item = item, dinv.ours = false, dinv.chosen = false, dinv.state = 0, dinv.pid = -1;
        // (only the 3-button dish window, Eat / Recipe / Cancel: the 2-button one is for RoastItem)
        if (LD8(scr + DINV_SW_THREE) && dish_read(item, &d) && dish_known(d.name)) {
            CoopDishOffer check = {.from = 1, .to = 2, .id = 1, .area = 1, .to_pid = 1, .dish = d};
            if (coop_dish_offer_ok(&check)) {
                dinv.dish = d, dinv.ours = true;
                dinv_augment(c, scr);
            }
        }
        return;
    }
    if (!dinv.ours || scr != dinv.scr || item != dinv.item || !(gflags & DINV_BTN_SHOWN)) return;
    // Keep the grey state current while the window is open, but not after our give was picked: the window acts on the press
    // a few frames later and ignores it on a button greyed meanwhile (the queued give itself makes "near" false).
    if (dinv.chosen) return;
    bool near = dinv_near_now();
    if (near != dinv.near) dinv.near = near, dinv_vcall(c, give, 0x120, !near, 0, false);
    // Chosen: our button itself was pressed (button state +0x38: 3 cursor on it, 4 pressed; A on it -> 4, then the window
    // closes as for Cancel). B presses the Cancel button instead, never ours. A greyed button goes to 4 too, but the window
    // ignores it and stays open: refused here, with a notice.
    uint8_t state = LD8(give + 0x38);
    bool pressed = state == 4 && dinv.state != 4;
    dinv.state = state;
    if (pressed && !LD8(scr + DINV_SW_B_PRESSED)) {
        bool ok = near && dish_start(&dinv.dish, dinv.pid);
        dinv.chosen = ok;
        LOG("[coop] dishinv: give %s chosen: %s (player %d)\n", dinv.dish.name,
            ok ? "queued" : "refused (partner not close or busy)", dinv.pid);
        if (!ok) dish_status_set(dish_out.id ? DISHST_SENDING : DISHST_TOO_FAR);
    }
}

// Once per game frame (net_frame, after share_frame)
static void dish_frame_all(Cpu *c) {
    dish_frame(c);
    dishinv_frame(c);
}

RT_ON_RESET(coop_dish_reset) {
    dish_list_n = 0, dish_next_scan = 0, dish_mem = 0;
    dish_out.id = dish_in.id = 0;
    dish_out_pid = dish_in_pid = -1;
    memset(dish_last_result, 0, sizeof dish_last_result);
    memset(dish_reply, 0, sizeof dish_reply);
    dish_queued = dish_returning = false;
    __atomic_store_n(&dish_req_pending, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&dish_can_give, 0, __ATOMIC_RELEASE);
    dish_ui_n = 0;
    dish_status_set(DISHST_IDLE);
    memset(&dinv, 0, sizeof dinv);
    dinv_text = dinv_msg = dinv_label = 0;
}
