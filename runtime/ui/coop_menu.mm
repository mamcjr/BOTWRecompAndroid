// The menu's Multiplayer page: see coop_menu.h. Ported in spirit from SavageWind-Coop's Options > Co-op (MIT), rebuilt on
// our option rows (option_rows.mm) and text fields (osk.mm: the on-screen keyboard with a controller or a finger).
//
// Page, top to bottom: Enable co-op (settings coop_enabled: the co-op actor overlay is built at boot, so a restart),
// Player (nickname, marker colour), then either
//   - not in a room: Rooms on this network (listening: coop_net_discover), Join a room (address or link + password),
//     Create a room (port + password), or
//   - in a room: its address, password, an invite link to copy, the players (ping), Leave.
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
Uint64 g_copied_until;  // "Link copied" shown until (SDL ticks)

void say(const char *key, bool warn = true) { g_msg = key; g_msg_raw = false; g_msg_warn = warn; }
void say_raw(const std::string &text, bool warn = true) { g_msg = text; g_msg_raw = true; g_msg_warn = warn; }

void init_once(void) {
    if (g_inited) return;
    g_inited = true;
    snprintf(g_join, sizeof g_join, "%s", g_settings.coop_addr);
    if (g_settings.coop_port < 1 || g_settings.coop_port > 65535) g_settings.coop_port = kDefaultPort;
    snprintf(g_port_buf, sizeof g_port_buf, "%d", g_settings.coop_port);
}

void note(const char *text, bool warn) {
    ImGui::PushTextWrapPos(0);
    if (warn) ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "%s", text);
    else ImGui::TextDisabled("%s", text);
    ImGui::PopTextWrapPos();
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
    int port = atoi(g_port_buf);
    if (port < 1024 || port > 65535) port = kDefaultPort;
    g_settings.coop_port = port;
    snprintf(g_port_buf, sizeof g_port_buf, "%d", port);
    CoopNetConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.mode = COOP_MODE_HOST;
    cfg.port = port;
    snprintf(cfg.code, sizeof cfg.code, "%s", g_host_code);
    cfg.open_room = !g_host_code[strspn(g_host_code, " \t")];  // (no password: open - not a random code)
    snprintf(cfg.name, sizeof cfg.name, "%s", name);
    g_name_taken = false;
    if (!start_net(cfg, name)) return;
    g_joining = false;
    g_hosted_port = port;
    settings_save();
}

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
    if (!n) note(tr(SDL_GetTicks() - g_disc_since < 2500 ? "Looking for rooms on this Wi-Fi..." : "No rooms found. Friends must be on the same Wi-Fi network."), false);
    for (int i = 0; i < n; i++) {
        const CoopRoom &r = rooms[i];
        char label[COOP_NAME_LEN + 70], value[96];
        snprintf(label, sizeof label, "%s", r.name[0] ? r.name : r.addr);
        if (!r.same_build) snprintf(value, sizeof value, "%s", tr("Other version"));
        else snprintf(value, sizeof value, r.needs_code ? "%d/%d  %s" : "%d/%d", r.players, r.max_players, tr("Locked"));
        ImGui::PushID(i);
        if (!r.same_build) opt_disable_next();
        if (opt_action(label, value, r.same_build ? "Join this room. A locked room asks for its password first."
                                                  : "This room runs a different version of the co-op and can't be joined.",
                       false)) {
            snprintf(g_join, sizeof g_join, "%s:%d", r.addr, r.port);
            g_join_code[0] = 0;
            if (r.needs_code) say("This room needs a password: type it below, then press Join room.", false);
            else do_join();
        }
        ImGui::PopID();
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
             "The room's password, if the host set one. Leave it empty for an open room.");
    if (opt_button("Paste from clipboard", "Fills in the address and password from a copied invite link or address.")) {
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
    if (opt_button("Join room", "Connects to the room at that address.")) do_join();
}

void create_section(void) {
    opt_section("Create a room");
    if (opt_text("Port", g_port_buf, sizeof g_port_buf, "47000", "The UDP port friends connect to. Default 47000.")) {
        int p = atoi(g_port_buf);
        if (p < 1024 || p > 65535) p = kDefaultPort;
        g_settings.coop_port = p;
        snprintf(g_port_buf, sizeof g_port_buf, "%d", p);
        settings_save();
    }
    opt_text("Room password", g_host_code, sizeof g_host_code, "None (open room)",
             "Players need this password to join. Leave it empty and anyone who knows your address can join.");
    if (opt_button("Create room", "Starts a room here. Friends on your Wi-Fi find it in their list, or join with your address."))
        do_host();
}

void room_section(void) {
    CoopLobbyEntry lobby[COOP_MAX_PLAYERS];
    int n = coop_net_lobby(lobby, COOP_MAX_PLAYERS);
    if (n < 0) n = 0;
    bool host = coop_net_is_host();
    opt_section("Room");
    char addr[96] = "";
    if (host) {
        char ip[64];
        if (lan_address(ip, sizeof ip)) snprintf(addr, sizeof addr, "%s:%d", ip, g_hosted_port ? g_hosted_port : g_settings.coop_port);
    } else snprintf(addr, sizeof addr, "%s", g_peer);
    bool copy_addr = opt_action("Address", addr[0] ? addr : tr("Unknown"), "Friends on the same Wi-Fi type this to join. Press to copy.");
    if (copy_addr && addr[0]) SDL_SetClipboardText(addr);
    if (host) {
        const char *code = coop_net_room_code();
        opt_action("Room password", code && *code ? code : tr("None (open room)"), "Players need this password to join.");
        const char *ip = strchr(addr, ':');
        bool have = addr[0] && ip;
        bool copied = SDL_GetTicks() < g_copied_until;
        if (opt_action("Copy invite link", copied ? "Link copied" : "", "Copies a link with your address, port and password to send to friends.") && have) {
            char host_ip[64], link[300];
            snprintf(host_ip, sizeof host_ip, "%.*s", (int)(ip - addr), addr);
            coop_link_make(host_ip, atoi(ip + 1), code, link, sizeof link);
            SDL_SetClipboardText(link);
            g_copied_until = SDL_GetTicks() + 3000;
        }
    } else {
        opt_action("Connection", n > 1 ? "Connected" : "Connecting...", "");
    }
    opt_section("Players");
    for (int i = 0; i < n; i++) {
        const CoopLobbyEntry &p = lobby[i];
        char value[96] = "", ping[24] = "";
        if (p.ping_ms >= 0 && !p.me) snprintf(ping, sizeof ping, "%d ms", p.ping_ms);
        snprintf(value, sizeof value, "%s%s%s", p.me ? tr("You") : p.host ? tr("Host") : p.partner ? tr("Partner") : "",
                 (p.me || p.host || p.partner) && ping[0] ? "  " : "", ping);
        ImGui::PushID(i);
        opt_action(p.name[0] ? p.name : "?", value, "", false);
        ImGui::PopID();
    }
    if (opt_button("Leave room", "Leaves the room and restarts the game. Unsaved progress is lost.")) {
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
    opt_section("Multiplayer");
    if (!coop_menu_available()) {
        coop_menu_leave();
        note(tr("Co-op is only available for game version 1.9.0. Choose that version on the start screen to use it."), false);
        opt_end();
        return;
    }
    if (opt_toggle("Enable co-op", &g_settings.coop_enabled, false,
                   "Prepares the game for co-op at the next start. Turn it off to play solo as usual."))
        settings_save();
    bool ready = g_settings.coop_enabled && rt_coop_wanted();  // (the overlay was built at this boot)
    if (g_settings.coop_enabled && !rt_coop_wanted() && in_game) {
        note(tr("Co-op is on, but the game must restart to use it. Unsaved progress is lost."), true);
        if (opt_button("Restart the game now", "Restarts the game at once. Unsaved progress is lost.")) rt_request_reboot(kRebootGame);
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

    if (on) {
        coop_menu_leave();
        room_section();
    } else if (!g_settings.coop_enabled) {
        coop_menu_leave();
        note(tr("To play co-op, turn on Enable co-op and restart the game."), false);
    } else if (!in_game) {
        coop_menu_leave();
        note(tr("Create or join a room from this page once the game is running."), false);
    } else if (!ready) {
        coop_menu_leave();
    } else {
        rooms_section();
        join_section();
        create_section();
    }
    if (!g_msg.empty()) {
        ImGui::Spacing();
        note(g_msg_raw ? g_msg.c_str() : tr(g_msg.c_str()), g_msg_warn);
    }
    opt_end();
}
