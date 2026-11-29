// The menu's Multiplayer page: see coop_menu.h. Ported in spirit from SavageWind-Coop's Options > Co-op (MIT), rebuilt on
// our option rows (option_rows.mm) and text fields (osk.mm: the on-screen keyboard with a controller or a finger).
//
// Page (BOTW Mobile UI v2.1, design/mobile-menu-v2), top to bottom: Enable co-op (settings coop_enabled: the co-op
// actor overlay is built at boot, so a restart), Player (nickname, marker colour), then either
//   - not in a room: Rooms on this network (cards; a locked one asks its password in place: coop_net_discover), Join a
//     room (address or link + password), Create a room (room name, port, password), or
//   - in a room: its name, address, password, an invite link to copy, the players (ping), Leave (asks first: the game
//     restarts).
// The room's name travels in the LAN beacon's name field (coop_net.c: older builds put the host's nickname there).
// Threads: everything here runs on the UI's thread, inside the menu's frame.
#include "coop_menu.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <string>

#include "i18n.h"
#include "imgui.h"
#include "option_rows.h"
#include "osk.h"
#include "ui_theme.h"

#if defined(__ANDROID__) || defined(__linux__)
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#endif

extern "C" {
#include "../coop_net.h"
#include "../paths.h"
#include "../settings.h"
bool rt_coop_wanted(void);        // (coop.c: the overlay is built in this run; must be fixed at boot)
void rt_request_reboot(int kind);  // (main.c) 1: RT_REBOOT_GAME, the game again at once
}

namespace {

const int kDefaultPort = 47000;
const int kRebootGame = 1;  // (rt.h RT_REBOOT_GAME)
const char *kScheme = "botwcoop://";

// ------------------------------------------------------------------------------------------------------ state
char g_join[160];       // the address or link typed in Join a room
char g_join_code[64];   // the password typed there
char g_host_code[64];   // the password of the room to create
char g_port_buf[8];     // the port of the room to create (text)
bool g_inited;
bool g_joining;         // we started as a guest (to notice a refusal)
bool g_name_taken;      // the host refused our nickname (another player has it)
std::string g_msg;      // the last outcome (English key, or an already formatted text when g_msg_raw)
bool g_msg_raw, g_msg_warn;
char g_peer[160];       // who we joined ("ip:port")
int g_hosted_port;      // the port of the room we host
bool g_disc_on;         // listening for rooms
Uint64 g_disc_since;

void say(const char *key, bool warn = true) { g_msg = key; g_msg_raw = false; g_msg_warn = warn; }
void say_raw(const std::string &text, bool warn = true) { g_msg = text; g_msg_raw = true; g_msg_warn = warn; }

void init_once(void) {
    if (g_inited) return;
    g_inited = true;
    snprintf(g_join, sizeof g_join, "%s", g_settings.coop_addr);
    if (g_settings.coop_port < 1 || g_settings.coop_port > 65535) g_settings.coop_port = kDefaultPort;
    snprintf(g_port_buf, sizeof g_port_buf, "%d", g_settings.coop_port);
}

// ------------------------------------------------------------------------------------------------------ links
int hex_val(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

bool host_char(unsigned char c) { return isalnum(c) || c == '.' || c == '-' || c == '_'; }

// This device's address on the Wi-Fi (IPv4 text), cached for a few seconds
bool lan_address(char *out, size_t cap) {
    static char cached[64];
    static Uint64 at;
    static bool have, fresh;
    Uint64 now = SDL_GetTicks();
    if (!fresh || now - at > 3000) {
        fresh = true, at = now, have = false, cached[0] = 0;
#if defined(__ANDROID__) || defined(__linux__)
        struct ifaddrs *list = NULL;
        if (getifaddrs(&list) == 0) {
            int best = 0;
            for (struct ifaddrs *a = list; a; a = a->ifa_next) {
                if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || !(a->ifa_flags & IFF_UP) || (a->ifa_flags & IFF_LOOPBACK)) continue;
                uint32_t ip = ntohl(((struct sockaddr_in *)a->ifa_addr)->sin_addr.s_addr);
                int score = 1;
                if (!strncmp(a->ifa_name, "wlan", 4) || !strncmp(a->ifa_name, "swlan", 5) || !strncmp(a->ifa_name, "ap", 2)) score += 4;
                if (strstr(a->ifa_name, "rmnet") || strstr(a->ifa_name, "ccmni")) score -= 1;  // (the mobile network)
                if ((ip >> 24) == 10 || (ip >> 16) == 0xC0A8 || (ip >> 20) == 0xAC1) score += 2;  // (private ranges)
                if (score > best) {
                    best = score;
                    inet_ntop(AF_INET, &((struct sockaddr_in *)a->ifa_addr)->sin_addr, cached, sizeof cached);
                    have = true;
                }
            }
            freeifaddrs(list);
        }
#endif
    }
    if (!have) return false;
    snprintf(out, cap, "%s", cached);
    return true;
}

}  // namespace

bool coop_link_parse(const char *text, char *addr, size_t addr_cap, int *port, char *code, size_t code_cap) {
    if (!text) return false;
    std::string s = text;
    size_t b = 0, e = s.size();
    while (b < e && isspace((unsigned char)s[b])) b++;
    while (e > b && isspace((unsigned char)s[e - 1])) e--;
    s = s.substr(b, e - b);
    if (!strncasecmp(s.c_str(), kScheme, strlen(kScheme))) s.erase(0, strlen(kScheme));
    size_t cut = s.find_first_of("?#");
    if (cut != std::string::npos) s.erase(cut);
    std::string cd;
    size_t slash = s.find('/');
    if (slash != std::string::npos) {
        std::string raw = s.substr(slash + 1);
        while (!raw.empty() && raw.back() == '/') raw.pop_back();
        for (size_t i = 0; i < raw.size(); i++) {
            if (raw[i] == '%' && i + 2 < raw.size() + 0 && hex_val(raw[i + 1]) >= 0 && hex_val(raw[i + 2]) >= 0) {
                cd += (char)(hex_val(raw[i + 1]) * 16 + hex_val(raw[i + 2]));
                i += 2;
            } else cd += raw[i];
        }
        s.erase(slash);
    }
    int p = 0;
    size_t colon = s.rfind(':');
    if (colon != std::string::npos) {
        std::string ps = s.substr(colon + 1);
        if (ps.empty() || ps.size() > 5) return false;
        for (char c : ps) if (!isdigit((unsigned char)c)) return false;
        p = atoi(ps.c_str());
        if (p < 1 || p > 65535) return false;
        s.erase(colon);
    }
    if (s.empty() || s.size() >= 100 || cd.size() >= code_cap || s.size() >= addr_cap) return false;
    for (char c : s) if (!host_char((unsigned char)c)) return false;
    snprintf(addr, addr_cap, "%s", s.c_str());
    snprintf(code, code_cap, "%s", cd.c_str());
    if (port) *port = p;
    return true;
}

void coop_link_make(const char *addr, int port, const char *code, char *out, size_t cap) {
    std::string s = kScheme;
    s += addr;
    char p[16];
    snprintf(p, sizeof p, ":%d", port);
    s += p;
    if (code && *code) {
        s += '/';
        for (const char *c = code; *c; c++) {
            unsigned char u = (unsigned char)*c;
            if (isalnum(u) || u == '-' || u == '_' || u == '.' || u == '~') s += (char)u;
            else {
                char h[4];
                snprintf(h, sizeof h, "%%%02X", u);
                s += h;
            }
        }
    }
    snprintf(out, cap, "%s", s.c_str());
}

bool coop_menu_available(void) { return rt_game_version() == 190; }

void coop_menu_leave(void) {
    if (g_disc_on) coop_net_discover(false);
    g_disc_on = false;
}

void coop_menu_icon(ImDrawList *dl, ImVec2 c, float r, ImU32 col, float t) {  // (two people: heads and shoulders)
    dl->AddCircle(ImVec2(c.x - r * 0.42f, c.y - r * 0.4f), r * 0.36f, col, 16, t);
    dl->AddCircle(ImVec2(c.x + r * 0.5f, c.y - r * 0.25f), r * 0.3f, col, 16, t);
    dl->PathArcTo(ImVec2(c.x - r * 0.42f, c.y + r * 0.85f), r * 0.8f, 3.14159f, 6.28318f, 14);
    dl->PathStroke(col, 0, t);
    dl->PathArcTo(ImVec2(c.x + r * 0.5f, c.y + r * 0.75f), r * 0.58f, 3.6f, 6.0f, 10);
    dl->PathStroke(col, 0, t);
}

namespace {

// The nickname as it goes on the wire; "" when there is none
bool clean_name(char out[COOP_NAME_LEN]) {
    coop_name_clean(g_settings.coop_name, out);
    return out[0] != 0;
}

void room_name_now(char out[COOP_NAME_LEN]);  // (below)

bool start_net(const CoopNetConfig &cfg, const char *name) {
    coop_menu_leave();
    coop_net_set_name(name);
    coop_net_set_tint(g_settings.coop_tint);
    if (!coop_net_start(&cfg)) {
        const char *why = coop_net_error();
        char line[300];
        snprintf(line, sizeof line, tr("Could not start: %s"), why && *why ? tr(why) : "?");
        say_raw(line);
        return false;
    }
    coop_net_set_name(name);
    coop_net_set_tint(g_settings.coop_tint);
    g_msg.clear();
    return true;
}

void do_join(void) {
    char name[COOP_NAME_LEN];
    if (!clean_name(name)) return say("Type a nickname first.");
    char addr[128], code[64];
    int port = 0;
    if (!coop_link_parse(g_join, addr, sizeof addr, &port, code, sizeof code))
        return say("Could not read this address. Use IP, IP:port or a botwcoop:// link.");
    if (!port) port = kDefaultPort;
    if (code[0]) snprintf(g_join_code, sizeof g_join_code, "%s", code);  // (a link carries its password)
    CoopNetConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.mode = COOP_MODE_JOIN;
    cfg.port = 0;
    snprintf(cfg.peer, sizeof cfg.peer, "%s:%d", addr, port);
    snprintf(cfg.code, sizeof cfg.code, "%s", g_join_code);
    snprintf(cfg.name, sizeof cfg.name, "%s", name);
    g_name_taken = false;
    if (!start_net(cfg, name)) return;
    g_joining = true;
    snprintf(g_peer, sizeof g_peer, "%s", cfg.peer);
    snprintf(g_settings.coop_addr, sizeof g_settings.coop_addr, "%s", cfg.peer);
    settings_save();
}

void do_host(void) {
    char name[COOP_NAME_LEN];
    if (!clean_name(name)) return say("Type a nickname first.");
    // (the port checked here, before the network: the field keeps what was typed)
    int port = g_port_buf[0] ? atoi(g_port_buf) : kDefaultPort;
    if (port < 1024 || port > 65535 || strspn(g_port_buf, "0123456789") != strlen(g_port_buf))
        return say("Use a port from 1024 to 65535.");
    g_settings.coop_port = port;
    CoopNetConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.mode = COOP_MODE_HOST;
    cfg.port = port;
    snprintf(cfg.code, sizeof cfg.code, "%s", g_host_code);
    cfg.open_room = !g_host_code[strspn(g_host_code, " \t")];  // (no password: open - not a random code)
    snprintf(cfg.name, sizeof cfg.name, "%s", name);
    room_name_now(cfg.room_name);  // (the name in the LAN list)
    g_name_taken = false;
    if (!start_net(cfg, name)) return;
    g_joining = false;
    g_hosted_port = port;
    settings_save();
}

// The room name a new room gets when none is typed: "<nickname>'s room", as the beacon carries it (cut to fit)
void default_room_name(char out[COOP_NAME_LEN]) {
    char nick[COOP_NAME_LEN], raw[96];
    if (!clean_name(nick)) snprintf(nick, sizeof nick, "%s", "Link");
    snprintf(raw, sizeof raw, tr("%s's room"), nick);
    coop_name_clean(raw, out);
}

// The room name typed, or the default one
void room_name_now(char out[COOP_NAME_LEN]) {
    coop_name_clean(g_settings.coop_room, out);
    if (!out[0]) default_room_name(out);
}

char g_join_room[COOP_NAME_LEN];  // the name of the room picked in the list (a guest's "Room" row)
CoopRoom g_locked;                // the locked room whose password is asked
char g_locked_code[64];

void rooms_section(void) {
    if (!g_disc_on) coop_net_discover(true), g_disc_on = true, g_disc_since = SDL_GetTicks();
    static CoopRoom rooms[16];
    int n = coop_net_rooms(rooms, 16);
    if (n < 0) n = 0;
    if (n > 16) n = 16;
    std::sort(rooms, rooms + n, [](const CoopRoom &a, const CoopRoom &b) {  // (stable rows: the list is newest first)
        int c = strcmp(a.addr, b.addr);
        return c ? c < 0 : a.port < b.port;
    });
    opt_section("Rooms on this network");
    if (!n) {
        if (SDL_GetTicks() - g_disc_since < 2500) opt_empty("Looking for rooms on this Wi-Fi...", NULL);
        else opt_empty("No rooms found.", "Make sure the devices are on the same Wi-Fi network.");
    }
    for (int i = 0; i < n; i++) {
        const CoopRoom &r = rooms[i];
        char count[24];
        snprintf(count, sizeof count, "%d / %d", r.players, r.max_players);
        ImGui::PushID(i);
        if (!r.same_build) opt_disable_next();
        bool hit = opt_card(r.name[0] ? r.name : r.addr,
                            !r.same_build ? "Different build - can't join" : r.needs_code ? "Password protected" : "Same Wi-Fi network",
                            r.needs_code ? 100 + ui::S_LOCK : ui::I_HOME, count,
                            !r.same_build ? "Other version" : r.needs_code ? "Password" : "Join");
        ImGui::PopID();
        if (!hit) continue;
        snprintf(g_join, sizeof g_join, "%s:%d", r.addr, r.port);
        snprintf(g_join_room, sizeof g_join_room, "%s", r.name);
        g_join_code[0] = 0;
        if (r.needs_code) {  // (its password in place: a modal over the list)
            g_locked = r, g_locked_code[0] = 0;
            ImGui::OpenPopup("##room_password");
        } else do_join();
    }
    opt_group_end();
    if (ui::modal_begin("##room_password")) {
        ui::modal_title(g_locked.name[0] ? g_locked.name : g_locked.addr);
        ui::modal_body("This room needs a password.");
        ImGui::PushFont(ui::font(ui::F_VALUE));
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        bool enter = ui_input_text("##pw", g_locked_code, sizeof g_locked_code,
                                   ImGuiInputTextFlags_Password | ImGuiInputTextFlags_EnterReturnsTrue, tr("Room password"),
                                   "Room password");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, 16 * ui::k));
        bool cancel = ui::button("Cancel", ui::B_SECONDARY);
        ImGui::SameLine(0, 12 * ui::k);
        bool join = ui::button("Join", ui::B_PRIMARY, ui::I_ARROW_RIGHT, true, !g_locked_code[0]) || (enter && g_locked_code[0]);
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) && !ui_text_busy()) cancel = true;
        if (join) {
            snprintf(g_join_code, sizeof g_join_code, "%s", g_locked_code);
            do_join();
        }
        if (join || cancel) ImGui::CloseCurrentPopup();
        ui::modal_end();
    }
}

void join_section(void) {
    opt_section("Join a room");
    if (opt_text("Address or link", g_join, sizeof g_join, "192.168.1.4:47000 or a link",
                 "The host's address (IP or IP:port), or the invite link the host copied (botwcoop://...).")) {
        char a[128], c[64];
        int p;
        if (coop_link_parse(g_join, a, sizeof a, &p, c, sizeof c) && c[0]) snprintf(g_join_code, sizeof g_join_code, "%s", c);
    }
    opt_text("Password", g_join_code, sizeof g_join_code, "None",
             "The room's password, if the host set one. Leave it empty for an open room.", OPT_TEXT_PASSWORD);
    opt_group_end();
    ui::actions_begin();
    ui::actions_next("Paste invite", ui::B_SECONDARY, ui::I_COPY);
    if (ui::button("Paste invite", ui::B_SECONDARY, ui::I_COPY)) {
        char *clip = SDL_HasClipboardText() ? SDL_GetClipboardText() : NULL;
        char a[128], c[64];
        int p = 0;
        if (clip && coop_link_parse(clip, a, sizeof a, &p, c, sizeof c)) {
            if (p) snprintf(g_join, sizeof g_join, "%s:%d", a, p);
            else snprintf(g_join, sizeof g_join, "%s", a);
            if (c[0]) snprintf(g_join_code, sizeof g_join_code, "%s", c);
            g_msg.clear();
        } else say("Nothing to paste: copy an address or link first.");
        if (clip) SDL_free(clip);
    }
    ui::actions_next("Join room", ui::B_PRIMARY, ui::I_ARROW_RIGHT);
    if (ui::button("Join room", ui::B_PRIMARY, ui::I_ARROW_RIGHT, true)) g_join_room[0] = 0, do_join();
    ui::actions_end();
}

void create_section(void) {
    opt_section("Create a room");
    {
        char def[COOP_NAME_LEN];
        default_room_name(def);
        if (opt_text("Room name", g_settings.coop_room, sizeof g_settings.coop_room, def,
                     "The name friends see in their list of rooms on this Wi-Fi. Empty: your nickname's room.")) {
            char clean[COOP_NAME_LEN];
            coop_name_clean(g_settings.coop_room, clean);
            snprintf(g_settings.coop_room, sizeof g_settings.coop_room, "%s", clean);
            settings_save();
        }
    }
    if (opt_text("Port", g_port_buf, sizeof g_port_buf, "47000", "Default 47000. From 1024 to 65535.", OPT_TEXT_NUMBER)) {
        int p = atoi(g_port_buf);
        if (p >= 1024 && p <= 65535) g_settings.coop_port = p, settings_save();
    }
    opt_text("Room password", g_host_code, sizeof g_host_code, "Leave it empty for an open room",
             "Players need this password to join. Leave it empty and anyone who knows your address can join.",
             OPT_TEXT_PASSWORD);
    opt_group_end();
    ui::actions_begin();
    ui::actions_next("Create room", ui::B_PRIMARY, ui::I_ARROW_RIGHT);
    if (ui::button("Create room", ui::B_PRIMARY, ui::I_ARROW_RIGHT, true)) do_host();
    ui::actions_end();
}

void room_section(void) {
    CoopLobbyEntry lobby[COOP_MAX_PLAYERS];
    int n = coop_net_lobby(lobby, COOP_MAX_PLAYERS);
    if (n < 0) n = 0;
    bool host = coop_net_is_host();
    opt_section("Room");
    const char *rn = host ? coop_net_room_name() : g_join_room;
    if (rn && *rn) opt_info("Room name", rn);
    char addr[96] = "";
    if (host) {
        char ip[64];
        if (lan_address(ip, sizeof ip)) snprintf(addr, sizeof addr, "%s:%d", ip, g_hosted_port ? g_hosted_port : g_settings.coop_port);
    } else snprintf(addr, sizeof addr, "%s", g_peer);
    if (opt_action("Address", addr[0] ? addr : tr("Unknown"), "Friends on the same Wi-Fi type this to join. Press to copy.") &&
        addr[0]) {
        SDL_SetClipboardText(addr);
        ui::toast("Address copied.");
    }
    if (host) {
        const char *code = coop_net_room_code();
        opt_info("Room password", code && *code ? "Protected" : "Open, no password",
                 code && *code ? "Players need this password to join." : "Anyone who knows your address can join.");
        const char *ip = strchr(addr, ':');
        bool have = addr[0] && ip;
        if (!have) opt_disable_next();
        if (opt_button("Copy invite link", "Copies a link with your address, port and password to send to friends.", "Copy",
                       ui::S_COPY)) {
            char host_ip[64], link[300];
            snprintf(host_ip, sizeof host_ip, "%.*s", (int)(ip - addr), addr);
            coop_link_make(host_ip, atoi(ip + 1), code, link, sizeof link);
            SDL_SetClipboardText(link);
            ui::toast("Link copied.");
        }
    } else {
        opt_info("Connection", n > 1 ? "Connected" : "Connecting...");
    }
    opt_section("Players");
    for (int i = 0; i < n; i++) {
        const CoopLobbyEntry &p = lobby[i];
        char role[96] = "", ping[24] = "";
        if (p.ping_ms >= 0 && !p.me) snprintf(ping, sizeof ping, "%d ms", p.ping_ms);
        snprintf(role, sizeof role, "%s%s%s", p.me ? tr("You") : "", p.me && p.host ? " - " : "",
                 p.host ? tr("Host") : p.partner ? tr("Partner") : "");
        ImGui::PushID(i);
        opt_info(p.name[0] ? p.name : "?", ping, role);
        ImGui::PopID();
    }
    opt_group_end();
    ui::actions_begin();
    ui::actions_next("Leave room", ui::B_DANGER);
    if (ui::button("Leave room", ui::B_DANGER)) ImGui::OpenPopup("##leave");
    ui::actions_end();
    {   // (the help line under the action)
        ImGui::Dummy(ImVec2(0, 10 * ui::k));
        ImVec2 p = ImGui::GetCursorScreenPos();
        float h = ui::text(ImGui::GetWindowDrawList(), ui::F_HELP, p, ui::col::text_secondary,
                           tr("Leaving restarts the game. Progress since the last save is lost."),
                           ImGui::GetContentRegionAvail().x, 1.5f);
        ImGui::Dummy(ImVec2(0, h));
    }
    if (ui::confirm("##leave", "Leave the room?", "The game restarts. Progress since the last save is lost.",
                    "Leave and restart", true) == 1) {
        coop_net_stop();
        g_joining = false;
        g_msg.clear();
        rt_request_reboot(kRebootGame);
    }
}

}  // namespace

void coop_menu_draw(float scale, bool in_game) {
    init_once();
    opt_begin("##coop", scale);
    opt_page("Multiplayer", "Explore Hyrule with your friends.", "Experimental");
    if (!coop_menu_available()) {
        coop_menu_leave();
        ui::notice("Co-op is only available for game version 1.9.0. Choose that version on the start screen to use it.");
        opt_end();
        return;
    }
    opt_section("Multiplayer");
    if (opt_toggle("Enable co-op", &g_settings.coop_enabled, false,
                   "Prepares the game for co-op at the next start. Turn it off to play solo as usual."))
        settings_save();
    bool ready = g_settings.coop_enabled && rt_coop_wanted();  // (the overlay was built at this boot)
    if (g_settings.coop_enabled && !rt_coop_wanted() && in_game) {
        if (opt_button("Restart the game now", "Co-op is on, but the game must restart to use it. Unsaved progress is lost.",
                       "Restart"))
            ImGui::OpenPopup("##restart");
        if (ui::confirm("##restart", "Restart the game?", "Co-op needs a restart. Progress since the last save is lost.",
                        "Restart", true) == 1)
            rt_request_reboot(kRebootGame);
    }

    opt_section("Player");
    if (opt_text("Nickname", g_settings.coop_name, sizeof g_settings.coop_name, "Type a nickname",
                 "The name the other players see. It is required to create or join a room.")) {
        char clean[COOP_NAME_LEN];
        coop_name_clean(g_settings.coop_name, clean);
        snprintf(g_settings.coop_name, sizeof g_settings.coop_name, "%s", clean);
        g_name_taken = false;
        if (g_msg == "That nickname is already in use in the room. Pick another one.") g_msg.clear();
        if (coop_net_on()) coop_net_set_name(clean);
        settings_save();
    }
    static const char *const tints[COOP_TINT_COUNT] = {"Automatic", "Red", "Blue", "Green", "Yellow", "Purple", "Black", "White"};
    if (opt_choice("Marker colour", &g_settings.coop_tint, tints, COOP_TINT_COUNT, COOP_TINT_NONE,
                   "The colour of your marker for the other players. Automatic lets the game pick.")) {
        coop_net_set_tint(g_settings.coop_tint);
        settings_save();
    }
    opt_group_end();

    bool on = coop_net_on();
    if (g_joining && !on) {  // a guest's network stopped: refused (the nickname) or the start failed
        g_joining = false;
        if (coop_net_name_taken()) g_name_taken = true;
        else if (coop_net_error()[0]) {
            char line[300];
            snprintf(line, sizeof line, tr("Could not start: %s"), tr(coop_net_error()));
            say_raw(line);
        }
    }
    if (g_name_taken && !on) say("That nickname is already in use in the room. Pick another one.");
    if (!g_msg.empty()) {  // (the outcome stays until the next try: errors in the error look)
        ImGui::Dummy(ImVec2(0, 18 * ui::k));
        ui::notice(g_msg_raw ? g_msg.c_str() : g_msg.c_str(), g_msg_warn);
    }

    if (on) {
        coop_menu_leave();
        room_section();
    } else if (!g_settings.coop_enabled) {
        coop_menu_leave();
        ImGui::Dummy(ImVec2(0, 18 * ui::k));
        ui::notice("To play co-op, turn on Enable co-op and restart the game.");
    } else if (!in_game) {
        coop_menu_leave();
        ImGui::Dummy(ImVec2(0, 18 * ui::k));
        ui::notice("Create or join a room from this page once the game is running. Your nickname and colour can be set now.");
    } else if (!ready) {
        coop_menu_leave();
    } else {
        rooms_section();
        join_section();
        create_section();
    }
    opt_end();
}
