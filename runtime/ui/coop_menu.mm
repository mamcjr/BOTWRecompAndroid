// The menu's Multiplayer page: see coop_menu.h. Ported in spirit from SavageWind-Coop's Options > Co-op (MIT), rebuilt on
// our option rows (option_rows.mm) and text fields (osk.mm: the on-screen keyboard with a controller or a finger).
//
// Page (BOTW Mobile UI v2.1, design/mobile-menu-v2), top to bottom: Enable co-op (settings coop_enabled: the co-op
// actor overlay is built at boot, so a restart), Player (nickname, marker colour), then either
//   - not in a room: Rooms on this network (cards; a locked one asks its password in place: coop_net_discover), Join a
//     room (address or link + password), Create a room (room name, port, password), or
//   - in a room: its name, address, password, an invite link to copy, the players (ping), Leave (asks first: the game
//     restarts). A guest is offered the host's world first (runtime/coop_session.c: "Enter X's world", or "Just connect").
// In the host's world (this boot plays the session's save) the page says so, also while the network reconnects, and Leave
// brings the Link home.
// The room's name travels in the LAN beacon's name field (coop_net.c: older builds put the host's nickname there).
// Threads: everything here runs on the UI's thread, inside the menu's frame.
#include "coop_menu.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>
#if defined(__ANDROID__)
#include <jni.h>
#endif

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
#include "../coop_session.h"
#include "../paths.h"
#include "../settings.h"
}  // (rt_coop_wanted, rt_request_reboot: coop_session.h)

namespace {

const int kDefaultPort = 47000;
const int kRebootGame = 1;  // (rt.h RT_REBOOT_GAME)
const char *kScheme = "botwcoop://";

// ------------------------------------------------------------------------------------------------------ state
char g_join[160];       // the address or link typed in Join a room
char g_join_code[64];   // the password typed there
char g_host_code[64];   // the password of the room to create
char g_pc_join[160], g_pc_join_code[64];  // the PC host address and room code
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

// ------------------------------------------------------------------------------------------------------ internet
// A private / link-local / loopback address (the same network), as opposed to a public one, a VPN (100.64.0.0/10) or a
// name: the game then plays over the internet and uses mobile data when the phone is not on Wi-Fi.
bool addr_is_lan(const char *host) {
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (sscanf(host, "%u.%u.%u.%u", &a, &b, &c, &d) == 4)
        return a == 10 || a == 127 || (a == 192 && b == 168) || (a == 172 && b >= 16 && b <= 31) || (a == 169 && b == 254);
    if (strchr(host, ':')) return !strncasecmp(host, "fe80", 4) || !strncasecmp(host, "fc", 2) || !strncasecmp(host, "fd", 2) || !strcmp(host, "::1");
    return false;
}
// The pasted text holds an invite code ("BOTW-...")?
bool has_invite_prefix(const char *text) {
    std::string low = text ? text : "";
    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char ch) { return (char)tolower(ch); });
    return low.find("botw-") != std::string::npos;
}
bool g_just_connect;   // this room: everyone in the own world, the host's world is not offered again
bool g_peer_invite;    // we joined with an invite code
bool g_peer_internet;  // ...or with an address that is not on this network: the data notice
bool g_want_reply;     // "Copy reply code" was pressed: copy it as soon as this device's address is known
const char *cand_name(int kind) {
    return kind == COOP_CAND_LAN ? "the same network" : kind == COOP_CAND_IPV6 ? "IPv6" : "the internet";
}
// This device's other addresses (a VPN's, an IPv6), cached for a few seconds
int local_extras(CoopLocalAddr *out, int max) {
    static CoopLocalAddr cache[8];
    static int n;
    static Uint64 at;
    static bool fresh;
    Uint64 now = SDL_GetTicks();
    if (!fresh || now - at > 3000) fresh = true, at = now, n = coop_net_local_addrs(cache, 8);
    int m = 0;
    for (int i = 0; i < n && m < max; i++)
        if (cache[i].kind != COOP_ADDR_LAN) out[m++] = cache[i];
    return m;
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
    bool v6 = false;  // "[2001:db8::1]:47000", or an IPv6 literal without brackets (no port then)
    size_t colon = s.rfind(':');
    if (!s.empty() && s[0] == '[') {
        size_t close = s.find(']');
        if (close == std::string::npos) return false;
        std::string rest = s.substr(close + 1);
        s = s.substr(1, close - 1);
        v6 = true;
        if (!rest.empty()) {
            if (rest[0] != ':') return false;
            colon = s.size(), s += rest;  // (the port is parsed below from what follows that colon)
        } else colon = std::string::npos;
    } else if (std::count(s.begin(), s.end(), ':') >= 2) v6 = true, colon = std::string::npos;
    if (colon != std::string::npos) {
        std::string ps = s.substr(colon + 1);
        if (ps.empty() || ps.size() > 5) return false;
        for (char c : ps) if (!isdigit((unsigned char)c)) return false;
        p = atoi(ps.c_str());
        if (p < 1 || p > 65535) return false;
        s.erase(colon);
    }
    if (s.empty() || s.size() >= 100 || cd.size() >= code_cap || s.size() >= addr_cap) return false;
    if (v6) {
        for (char c : s) if (!isxdigit((unsigned char)c) && c != ':' && c != '.') return false;
    } else {
        for (char c : s) if (!host_char((unsigned char)c)) return false;
    }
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

bool start_net(const CoopNetConfig &cfg, const char *name, bool pc = false) {
    coop_menu_leave();
    coop_net_set_name(name);
    coop_net_set_pc_mode(pc);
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
    char addr[128], code[64], invite[160];
    int port = 0;
    CoopNetConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.mode = COOP_MODE_JOIN;
    cfg.port = 0;
    bool by_invite = coop_net_invite_normalize(g_join, invite, sizeof invite);  // (an invite code: its addresses are probed)
    if (by_invite) {
        snprintf(cfg.peer, sizeof cfg.peer, "%s", invite);
        addr[0] = 0;
    } else {
        if (has_invite_prefix(g_join)) return say("This invite code is not valid. Ask the host to copy it again.");
        if (!coop_link_parse(g_join, addr, sizeof addr, &port, code, sizeof code))
            return say("Could not read this address. Use IP, IP:port, [IPv6]:port, an invite code or a botwcoop:// link.");
        if (!port) port = kDefaultPort;
        if (code[0]) snprintf(g_join_code, sizeof g_join_code, "%s", code);  // (a link carries its password)
        if (strchr(addr, ':')) snprintf(cfg.peer, sizeof cfg.peer, "[%s]:%d", addr, port);  // (an IPv6 literal)
        else snprintf(cfg.peer, sizeof cfg.peer, "%s:%d", addr, port);
    }
    snprintf(cfg.code, sizeof cfg.code, "%s", g_join_code);  // (an invite carries the room's password: empty here is fine)
    snprintf(cfg.name, sizeof cfg.name, "%s", name);
    g_name_taken = false;
    if (!start_net(cfg, name)) return;
    g_joining = true, g_just_connect = false;
    g_peer_invite = by_invite, g_want_reply = false;
    g_peer_internet = by_invite || !addr_is_lan(addr);
    snprintf(g_peer, sizeof g_peer, "%s", by_invite ? tr("Invite code") : cfg.peer);
    if (!by_invite) snprintf(g_settings.coop_addr, sizeof g_settings.coop_addr, "%s", cfg.peer);  // (an invite is for one session)
    settings_save();
}

// A room is the world the host is in: not from the title screen
bool can_host(void) { return rt_coop_save_loaded(); }

void do_host(void) {
    if (!can_host()) return say("Load your save first, then create the room.");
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
    snprintf(cfg.name, sizeof cfg.name, "%s", name);
    room_name_now(cfg.room_name);  // (the name in the LAN list)
    g_name_taken = false;
    if (!start_net(cfg, name)) return;
    g_joining = false;
    g_peer_invite = g_peer_internet = g_want_reply = false;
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
    if (opt_text("Address or link", g_join, sizeof g_join, "192.168.1.4:47000, a link or an invite code",
                 "The host's address (IP, IP:port or [IPv6]:port), the invite link the host copied (botwcoop://...) or an "
                 "invite code (BOTW-...).")) {
        char a[128], c[64];
        int p;
        if (coop_link_parse(g_join, a, sizeof a, &p, c, sizeof c) && c[0]) snprintf(g_join_code, sizeof g_join_code, "%s", c);
    }
    {   // (a address that is not on this network: the game then uses mobile data)
        char a[128], c[64], inv[160];
        int p;
        bool internet = coop_net_invite_normalize(g_join, inv, sizeof inv) ||
                        (g_join[0] && coop_link_parse(g_join, a, sizeof a, &p, c, sizeof c) && !addr_is_lan(a));
        if (internet) opt_info("Data use", "Over the internet the game uses mobile data: roughly 0.3 to 1 GB per hour on each device.");
    }
    opt_text("Password", g_join_code, sizeof g_join_code, "None",
             "The room's password, if the host set one. Leave it empty for an open room.", OPT_TEXT_PASSWORD);
    opt_group_end();
    ui::actions_begin();
    ui::actions_next("Paste invite", ui::B_SECONDARY, ui::I_COPY);
    if (ui::button("Paste invite", ui::B_SECONDARY, ui::I_COPY)) {
        char *clip = SDL_HasClipboardText() ? SDL_GetClipboardText() : NULL;
        char a[128], c[64], inv[160];
        int p = 0;
        if (clip && coop_net_invite_normalize(clip, inv, sizeof inv)) {  // (an invite code, from a message with other text)
            snprintf(g_join, sizeof g_join, "%s", inv);
            g_msg.clear();
        } else if (clip && coop_link_parse(clip, a, sizeof a, &p, c, sizeof c)) {
            if (p) snprintf(g_join, sizeof g_join, strchr(a, ':') ? "[%s]:%d" : "%s:%d", a, p);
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
    opt_text("Room code", g_host_code, sizeof g_host_code, "Random",
             "The PC player types this phone's address and this code. Leave it empty to get a random code.",
             OPT_TEXT_PASSWORD);
    opt_group_end();
    if (!can_host()) ImGui::Dummy(ImVec2(0, 18 * ui::k)), ui::notice("Load your save first, then create the room.");
    ui::actions_begin();
    ui::actions_next("Create room", ui::B_PRIMARY, ui::I_ARROW_RIGHT);
    if (ui::button("Create room", ui::B_PRIMARY, ui::I_ARROW_RIGHT, true, !can_host())) do_host();
    ui::actions_end();
}

// "Play over the internet" (runtime/coop_stun.inc): the host asks a public STUN server for its address and copies an
// invite code; a guest that joined with one sees how the connection goes and can copy a reply code for the host.
void internet_section(bool host) {
    CoopInternetStatus st;
    coop_net_internet_status(&st);
    char line[200], code[256];
    if (g_want_reply && st.state == COOP_INET_READY && coop_net_reply(code, sizeof code)) {  // (the reply code the guest asked for)
        g_want_reply = false;
        SDL_SetClipboardText(code);
        ui::toast("Reply code copied. Send it back to the host.");
    }
    if (g_want_reply && st.state == COOP_INET_FAILED) {
        g_want_reply = false;
        say("Not found: the STUN server did not answer. Check the connection.");
    }
    opt_section("Play over the internet");
    if (host && !(coop_net_room_code() && coop_net_room_code()[0])) {  // (an open room's key is everybody's)
        opt_group_end();
        ui::notice("Set a room password first: over the internet, an open room can be joined by anyone. Leave and create the room with one.");
        return;
    }
    if (host) {
        if (st.state == COOP_INET_IDLE) {
            if (opt_button("Get invite code",
                           "Asks a public STUN server (Cloudflare) for this device's address and makes an invite code with it. "
                           "The code contains your IP address: send it only to friends.",
                           "Get code", ui::S_COPY))
                coop_net_internet(true);
        } else {
            opt_info("Internet status", st.state == COOP_INET_ASKING ? "Asking for this device's address..."
                                      : st.state == COOP_INET_READY ? "Ready: copy the invite code and send it to your friends."
                                                                    : "Not found: the STUN server did not answer. Check the connection.");
            bool have = st.state != COOP_INET_ASKING && coop_net_invite(code, sizeof code);
            if (!have) opt_disable_next();
            if (opt_button("Copy invite code",
                           "Copies the code with your addresses, port and password. Friends paste it in Join a room. It "
                           "contains your IP address: send it only to friends.",
                           "Copy", ui::S_COPY) && have) {
                SDL_SetClipboardText(code);
                ui::toast("Invite code copied.");
            }
            if (opt_button("Paste reply code",
                           "If a friend can't connect with the invite code, they send a reply code back. Paste it here so this "
                           "device opens the way to them too.",
                           "Paste", ui::S_COPY)) {
                char *clip = SDL_HasClipboardText() ? SDL_GetClipboardText() : NULL;
                if (clip && coop_net_accept_reply(clip)) ui::toast("Reply code accepted: connecting to your friend...");
                else say("That is not a reply code. Ask your friend to copy it again.");
                if (clip) SDL_free(clip);
            }
            if (st.punch_s > 0) {
                snprintf(line, sizeof line, tr("Opening the way to your friend... %d s"), st.punch_s);
                opt_info("Connection", line);
            }
        }
        CoopLocalAddr extra[4];
        int m = local_extras(extra, 4), port = g_hosted_port ? g_hosted_port : g_settings.coop_port;
        for (int i = 0; i < m; i++) {  // (every address of this device: the VPN's and the IPv6, each to copy)
            bool v6 = extra[i].kind == COOP_ADDR_IPV6;
            char full[110];
            ImGui::PushID(i);  // (two IPv6 addresses: two rows of the same name - ImGui said "conflicting ID" over the menu)
            snprintf(full, sizeof full, v6 ? "[%s]:%d" : "%s:%d", extra[i].addr, port);
            if (opt_action(v6 ? "IPv6 address" : "VPN address (Tailscale)", full,
                           v6 ? "Press to copy. Friends with IPv6 type this to join." : "Press to copy. Friends on the same VPN type this to join.")) {
                SDL_SetClipboardText(full);
                ui::toast("Address copied.");
            }
            ImGui::PopID();
        }
        if (st.nat_hard) {
            opt_group_end();
            ui::notice("A direct connection probably won't work on this network: use Tailscale or the same Wi-Fi.");
            return;
        }
    } else if (g_peer_invite) {
        if (st.probe == COOP_PROBE_PROBING || st.probe == COOP_PROBE_TIMEOUT) {
            if (st.probe == COOP_PROBE_TIMEOUT) snprintf(line, sizeof line, "%s", tr("The host has not answered for 20 s. Still trying."));
            else snprintf(line, sizeof line, tr("Looking for the host... %d s"), st.probe_s);
        } else if (st.probe == COOP_PROBE_CONNECTED)
            snprintf(line, sizeof line, tr("Connected through %s (%d ms)"), tr(cand_name(st.via)), st.rtt_ms < 0 ? 0 : st.rtt_ms);
        else line[0] = 0;
        if (line[0]) opt_info("Invite code", line);
        if (opt_button("Copy reply code",
                       "If it doesn't connect, send this code back to the host. This asks a public STUN server (Cloudflare) for "
                       "this device's address, and the code contains your IP address.",
                       "Copy", ui::S_COPY)) {
            if (st.state == COOP_INET_IDLE) coop_net_internet(true);
            if (coop_net_reply(code, sizeof code) && st.state == COOP_INET_READY) {
                SDL_SetClipboardText(code);
                ui::toast("Reply code copied. Send it back to the host.");
            } else {
                g_want_reply = true;
                ui::toast("Asking for this device's address...");
            }
        }
        if (st.nat_hard) {
            opt_group_end();
            ui::notice("A direct connection probably won't work on this network: use Tailscale or the same Wi-Fi.");
            return;
        }
    }
    if (g_peer_internet && !host) opt_info("Data use", "Over the internet the game uses mobile data: roughly 0.3 to 1 GB per hour on each device.");
    opt_group_end();
}

// ------------------------------------------------------------------------------------------------------ PC compatibility mode
// Join a Savage Wind Co-op 0.6 / 0.7 host by IPv4 address and room code.
void do_join_pc(void) {
    char name[COOP_NAME_LEN];
    if (!clean_name(name)) return say("Type a nickname first.");
    char addr[128], code[64];
    int port = 0;
    if (!coop_link_parse(g_pc_join, addr, sizeof addr, &port, code, sizeof code) || strchr(addr, ':'))
        return say("Type the PC's IPv4 address, like 192.168.1.20 or 192.168.1.20:47000.");
    if (!port) port = kDefaultPort;
    if (code[0]) snprintf(g_pc_join_code, sizeof g_pc_join_code, "%s", code);
    if (!g_pc_join_code[strspn(g_pc_join_code, " 	")]) return say("Type the PC room's code first.");
    CoopNetConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.mode = COOP_MODE_JOIN;
    snprintf(cfg.peer, sizeof cfg.peer, "%s:%d", addr, port);
    snprintf(cfg.code, sizeof cfg.code, "%s", g_pc_join_code);
    snprintf(cfg.name, sizeof cfg.name, "%s", name);
    g_name_taken = false;
    if (!start_net(cfg, name, true)) return;
    g_joining = true, g_just_connect = true;  // (a PC has no world to offer)
    g_peer_invite = g_peer_internet = g_want_reply = false;
    g_join_room[0] = 0;
    snprintf(g_peer, sizeof g_peer, "%s", cfg.peer);
    snprintf(g_settings.coop_addr, sizeof g_settings.coop_addr, "%s", cfg.peer);
    settings_save();
}

void pc_section(void) {
    opt_section("Play with a PC (Savage Wind Co-op 0.6 / 0.7)");  // (protocol 125 .. 129: a 0.5.8.2 or older PC does not connect)
    opt_text("PC address", g_pc_join, sizeof g_pc_join, "192.168.1.20:47000",
             "The IP address and port of the PC that hosts, as its Co-op menu shows them.");
    opt_text("Room code", g_pc_join_code, sizeof g_pc_join_code, "ABCDEFGH",
             "Type the PC room's code first.");
    opt_group_end();
    ui::actions_begin();
    ui::actions_next("Join PC room", ui::B_PRIMARY, ui::I_ARROW_RIGHT);
    if (ui::button("Join PC room", ui::B_PRIMARY, ui::I_ARROW_RIGHT, true)) do_join_pc();
    ui::actions_end();
    ui::notice("PCs can join a room hosted on Android with this update. Older Android hosts accept phones only.", false);
}

// ------------------------------------------------------------------------------------------------------ the host's world
const char *session_error(int e) {
    switch (e) {
    case COOP_SES_E_NOT_CONNECTED: return "Not connected to the host yet. Wait a moment and try again.";
    case COOP_SES_E_NO_ANSWER: return "The host did not send its world. Both devices need the same version of this app.";
    case COOP_SES_E_LOST: return "The connection to the host was lost. Try again.";
    case COOP_SES_E_HOST_NO_SAVE: return "The host has no save to share yet. Ask them to save the game once.";
    case COOP_SES_E_HOST_IN_SESSION: return "The host is playing in someone else's world.";
    case COOP_SES_E_HOST_ERROR: return "The host's device could not read its save.";
    case COOP_SES_E_HOST_PLACE: return "The host's last save is in a place guests can't enter. Ask them to save in the open world.";
    case COOP_SES_E_OWN_SAVE: return "You have no save of your own yet. Save your game once first.";
    case COOP_SES_E_DAMAGED: return "The host's world arrived damaged or is of another game version. Try again.";
    case COOP_SES_E_GAME_FILES: return "The game files could not be read on this device.";
    case COOP_SES_E_DISK: return "The session could not be written. Check the free space of this device.";
    default: return "It did not work. Try again.";
    }
}
// "%s's world" texts: the host's name, or "the host" while unknown
const char *host_name(const CoopSessionStatus &st) { return st.host[0] ? st.host : tr("the host"); }

// A connected guest, in its own world: the host's world, or just the connection. True: the card took the place of the
// room's own "Connection" line.
void enter_card(const CoopSessionStatus &st) {
    char line[300];
    if (st.state == COOP_SES_OFF) {
        snprintf(line, sizeof line, tr("Enter %s's world"), host_name(st));
        ui_sheikah_heading(line, 1);
        ui::notice("Your save stays as it is. You bring your Link, as of your last save, with hearts, stamina, items and armor. "
                   "What your Link earns comes back with you when you leave. Progress in the world (shrines, towers, quests, "
                   "chests) stays with the host.");
        if (st.error) ui::notice(session_error(st.error), true);
        ImGui::Dummy(ImVec2(0, 6 * ui::k));
        ui::actions_begin();
        ui::actions_next("Just connect", ui::B_SECONDARY);
        if (ui::button("Just connect", ui::B_SECONDARY)) g_just_connect = true;
        ui::actions_next("Enter this world", ui::B_PRIMARY, ui::I_ARROW_RIGHT);
        if (ui::button("Enter this world", ui::B_PRIMARY, ui::I_ARROW_RIGHT, true, !st.connected)) coop_session_enter();
        ui::actions_end();
        ImGui::Dummy(ImVec2(0, 10 * ui::k));
        ImVec2 p = ImGui::GetCursorScreenPos();
        float h = ui::text(ImGui::GetWindowDrawList(), ui::F_HELP, p, ui::col::text_secondary,
                           tr("Entering restarts the game: save first. Just connect: everyone plays in their own world and only "
                              "sees the others."), ImGui::GetContentRegionAvail().x, 1.5f);
        ImGui::Dummy(ImVec2(0, h));
        return;
    }
    if (st.state == COOP_SES_DOWNLOADING) snprintf(line, sizeof line, tr("Receiving the world... %d%%"), st.percent);
    else if (st.state == COOP_SES_ASKING && st.waiting)
        snprintf(line, sizeof line, tr("Waiting for %s to enter the world..."), host_name(st));
    else
        snprintf(line, sizeof line, "%s",
                 tr(st.state == COOP_SES_ASKING ? "Asking the host for its world..."
                    : st.state == COOP_SES_PREPARING ? "Preparing your Link..." : "Ready: the game restarts now."));
    char title[300];
    snprintf(title, sizeof title, tr("Enter %s's world"), host_name(st));
    opt_section(title);
    opt_info("World", line);
    opt_group_end();
    if (st.state == COOP_SES_ASKING || st.state == COOP_SES_DOWNLOADING) {
        ui::actions_begin();
        ui::actions_next("Cancel", ui::B_SECONDARY);
        if (ui::button("Cancel", ui::B_SECONDARY)) coop_session_cancel();
        ui::actions_end();
    }
}
// In the host's world: the banner, and the way home. (The network may be reconnecting: then there is no room to show.)
void session_banner(const CoopSessionStatus &st) {
    char line[300];
    snprintf(line, sizeof line, tr("You are in %s's world"), host_name(st));
    opt_section(line);
    opt_info("World", st.state == COOP_SES_LEAVING ? "Leaving: the game restarts as soon as it has saved."
                      : st.connected ? "Connected" : "Reconnecting to the host...",
             "Your own save waits untouched. What your Link earns here comes back with you; the world's progress stays with the host.");
    opt_group_end();
}
void session_leave_button(const CoopSessionStatus &st) {
    ui::actions_begin();
    ui::actions_next("Leave this world", ui::B_DANGER);
    if (ui::button("Leave this world", ui::B_DANGER, ui::I_NONE, false, st.state == COOP_SES_LEAVING)) ImGui::OpenPopup("##leave_world");
    ui::actions_end();
    {
        ImGui::Dummy(ImVec2(0, 10 * ui::k));
        ImVec2 p = ImGui::GetCursorScreenPos();
        float h = ui::text(ImGui::GetWindowDrawList(), ui::F_HELP, p, ui::col::text_secondary,
                           tr("Save before leaving: what your Link earned up to the last save made here goes home."),
                           ImGui::GetContentRegionAvail().x, 1.5f);
        ImGui::Dummy(ImVec2(0, h));
    }
    if (ui::confirm("##leave_world", "Leave this world?",
                    "The game restarts in your own world. You keep your Link's hearts, stamina, items, armor, rupees and horses, as of "
                    "the last save made here, in a new save of yours. Shrines, towers, quests and chests of this world stay with the "
                    "host. Your earlier saves stay.",
                    "Leave and restart", true) == 1) {
        g_joining = false;
        g_peer_invite = g_peer_internet = g_want_reply = g_just_connect = false;
        g_msg.clear();
        coop_session_leave();
    }
}

#if defined(__ANDROID__)
void open_voice_dialog(const char *method) {
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject activity = (jobject)SDL_GetAndroidActivity();
    if (!env || !activity) return;
    jclass cls = env->GetObjectClass(activity);
    jmethodID show = cls ? env->GetMethodID(cls, method, "()V") : nullptr;
    if (show) env->CallVoidMethod(activity, show);
    if (cls) env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
}
enum VoiceAction { VOICE_STATE, VOICE_AUTO, VOICE_MIC, VOICE_LISTEN, VOICE_ROOM, VOICE_ROOM_MUTE, VOICE_VOLUME,
                   VOICE_MODE, VOICE_TOUCH_STATE, VOICE_TOUCH_INPUT };
int voice_command(VoiceAction action, int player = -1, int value = 0) {
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject activity = (jobject)SDL_GetAndroidActivity();
    if (!env || !activity) return 0;
    jclass cls = env->GetObjectClass(activity);
    jmethodID command = cls ? env->GetMethodID(cls, "coopVoiceCommand", "(III)I") : nullptr;
    int result = command ? env->CallIntMethod(activity, command, (jint)action, (jint)player, (jint)value) : 0;
    if (cls) env->DeleteLocalRef(cls);
    env->DeleteLocalRef(activity);
    return result;
}

enum PlayerIcon { PLAYER_MIC, PLAYER_SOUND, PLAYER_REMOVE };
bool player_button(PlayerIcon icon, const char *label, bool crossed, bool enabled, bool active = false) {
    ImGui::PushID((int)icon);
    float k = ui::k;
    ImGui::BeginDisabled(!enabled);
    bool clicked = ImGui::Button("##player_action", ImVec2(39 * k, 39 * k));
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", tr(label));
    ImVec2 lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
    ImVec2 c((lo.x + hi.x) / 2, (lo.y + hi.y) / 2);
    auto point = [c, k](float x, float y) { return ImVec2(c.x + x * k, c.y + y * k); };
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImU32 color = !enabled ? IM_COL32(129, 143, 142, 210)
        : active ? IM_COL32(125, 236, 195, 255) : IM_COL32(230, 214, 169, 255);
    float w = 1.7f * k;
    if (icon == PLAYER_REMOVE) {
        ui::icon(dl, ui::I_CLOSE, c, 16);
    } else if (icon == PLAYER_MIC) {
        coop_voice_mic_icon(dl, c, k, color, crossed);
    } else {
        const ImVec2 shape[] = {point(-8,-3), point(-5,-3), point(0,-7), point(0,7), point(-5,3), point(-8,3)};
        dl->AddPolyline(shape, 6, color, ImDrawFlags_Closed, w);
        dl->PathArcTo(point(1, 0), 5 * k, -0.9f, 0.9f, 8);
        dl->PathStroke(color, 0, w);
    }
    if (crossed && icon != PLAYER_MIC) dl->AddLine(point(-8, 8), point(8, -8), color, 2 * k);
    ImGui::PopID();
    return clicked;
}
#endif

void room_section(void) {
    CoopSessionStatus ses;
    coop_session_status(&ses);
    CoopLobbyEntry lobby[COOP_MAX_PLAYERS];
    int n = coop_net_lobby(lobby, COOP_MAX_PLAYERS);
    if (n < 0) n = 0;
    bool host = coop_net_is_host();
    bool pc = coop_net_pc_mode();  // the host uses protocol 125 .. 129 (the PC's)
    bool mixed = coop_net_world_locked_by_pc();
    bool in_world = ses.state == COOP_SES_IN || ses.state == COOP_SES_LEAVING;
    if (in_world) session_banner(ses);
    else if (!mixed && !host && (ses.state != COOP_SES_OFF || (ses.connected && !g_just_connect))) enter_card(ses);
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
        if (opt_action("Room code", code && *code ? code : tr("Open, no password"),
                       "Type this code on the PC to join. Press to copy.") && code && *code) {
            SDL_SetClipboardText(code);
            ui::toast("Code copied.");
        }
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
    if (!pc && (host || g_peer_invite || g_peer_internet)) internet_section(host);
    static int remove_pid;
    static uint64_t remove_session;
    static char remove_name[COOP_NAME_LEN];
    bool confirm_remove = false;
    opt_section("Players");
#if defined(__ANDROID__)
    int voice_config = voice_command(VOICE_STATE);
    bool voice_keyed = (voice_config & 4) != 0;
    if (host && voice_keyed) {
        bool allow = (voice_config & 2) != 0;
        if (opt_toggle("Room voice", &allow, true, "Allow players in this room to use voice chat."))
            voice_command(VOICE_ROOM, -1, allow);
    } else if (host && (!coop_net_room_code() || !*coop_net_room_code())) {
        ui::notice("Voice requires a room code.", false);
    }
#endif
    bool grid = ImGui::BeginTable("##coop_players", 5, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg);
    if (grid) {
        ImGui::TableSetupColumn("##player_name", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("##player_ping", ImGuiTableColumnFlags_WidthFixed, 78 * ui::k);
        ImGui::TableSetupColumn("##player_mic", ImGuiTableColumnFlags_WidthFixed, 40 * ui::k);
        ImGui::TableSetupColumn("##player_sound", ImGuiTableColumnFlags_WidthFixed, 40 * ui::k);
        ImGui::TableSetupColumn("##player_remove", ImGuiTableColumnFlags_WidthFixed, 40 * ui::k);
        for (int i = 0; i < n; i++) {
            const CoopLobbyEntry &p = lobby[i];
            ImGui::PushID(p.pid);
            ImGui::TableNextRow(0, 47 * ui::k);
            ImGui::TableSetColumnIndex(0);
            const char *name = p.name[0] ? p.name : "?";
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(name);
            ImGui::TableSetColumnIndex(1);
            ImGui::AlignTextToFramePadding();
            if (p.ping_ms >= 0 && !p.me) ImGui::Text("%d ms", p.ping_ms);
            else ImGui::TextUnformatted("—");
#if defined(__ANDROID__)
            int voice = p.pid >= 0 ? voice_command(VOICE_STATE, p.pid) : 0;
            bool mic = (voice & 2) != 0, muted = (voice & 4) != 0, blocked = (voice & 8) != 0;
            bool ready = (voice & 1) != 0;
            ImGui::TableSetColumnIndex(2);
            bool open_mic = (voice_config & 16) != 0;
            const char *enable_mic = open_mic ? "Open microphone" : "Enable push to talk";
            const char *mic_label = p.me ? (mic ? "Disable microphone" : enable_mic)
                                         : (blocked ? "Allow player to speak" : "Mute player for the room");
            bool mic_control = p.me ? !blocked && (!open_mic || ready || mic) : host && ready;
            if (player_button(PLAYER_MIC, mic_label, !mic || blocked, voice_keyed && mic_control, (voice & 16) != 0))
                voice_command(p.me ? VOICE_MIC : VOICE_ROOM_MUTE, p.pid);
            ImGui::TableSetColumnIndex(3);
            const char *sound_label = p.me ? (muted ? "Enable voice for me" : "Disable voice for me")
                                           : (muted ? "Unmute for me" : "Mute for me");
            if (player_button(PLAYER_SOUND, sound_label, muted, voice_keyed && (p.me || ready)))
                voice_command(VOICE_LISTEN, p.pid);
            ImGui::TableSetColumnIndex(4);
            if (host && !p.me && p.session && player_button(PLAYER_REMOVE, "Remove player", false, true)) {
                remove_pid = p.pid;
                remove_session = p.session;
                snprintf(remove_name, sizeof remove_name, "%s", name);
                confirm_remove = true;
            }
#else
            ImGui::TableSetColumnIndex(4);
            if (host && !p.me && p.session && ImGui::Button("X")) {
                remove_pid = p.pid;
                remove_session = p.session;
                snprintf(remove_name, sizeof remove_name, "%s", name);
                confirm_remove = true;
            }
#endif
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    opt_group_end();
    if (confirm_remove) ImGui::OpenPopup("##remove_player");
    char question[160];
    snprintf(question, sizeof question, tr("Remove %s from the room and disconnect their voice?"), remove_name);
    if (ui::confirm("##remove_player", "Remove player?", question, "Remove", true) == 1) {
        if (coop_net_remove_player(remove_pid, remove_session)) ui::toast("Player removed.");
        else ui::toast("That player has already left.");
    }
    if (in_world) return session_leave_button(ses);
    if (mixed) ui::notice("A PC is in the room. Each player stays in their own world.", false);
    if (pc && !host) {
        int hp = -1, rv = -1;
        coop_net_pc_host_settings(&hp, &rv);
        (void)hp;  // (its enemy life is applied here too: coop_enemies.inc ENEMYHP)
        if (rv > 0)
            ui::notice("The PC host changed what happens when a player dies. This phone does not support that, so nobody can be revived.", true);
    }
    ui::actions_begin();
    if (!mixed && !host && g_just_connect) {
        ui::actions_next("Enter the host's world", ui::B_SECONDARY);
        if (ui::button("Enter the host's world", ui::B_SECONDARY)) g_just_connect = false;
    }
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
        coop_session_cancel();
        coop_net_stop();
        g_joining = false;
        g_peer_invite = g_peer_internet = g_want_reply = g_just_connect = false;
        g_msg.clear();
        rt_request_reboot(kRebootGame);
    }
}

}  // namespace

#ifdef __ANDROID__
int coop_voice_touch_state() { return voice_command(VOICE_TOUCH_STATE); }
void coop_voice_touch_input(int value) { voice_command(VOICE_TOUCH_INPUT, -1, value); }

void coop_voice_mic_icon(ImDrawList *dl, ImVec2 center, float scale, ImU32 color, bool crossed) {
    auto point = [center, scale](float x, float y) {
        return ImVec2(center.x + x * scale, center.y + y * scale);
    };
    float stroke = 1.7f * scale;
    dl->AddRect(point(-3, -8), point(3, 2), color, 3 * scale, 0, stroke);
    dl->PathArcTo(center, 6 * scale, 0, 3.14159265f, 10);
    dl->PathStroke(color, 0, stroke);
    dl->AddLine(point(0, 6), point(0, 9), color, stroke);
    dl->AddLine(point(-3, 9), point(3, 9), color, stroke);
    if (crossed) dl->AddLine(point(-8, 8), point(8, -8), color, 2 * scale);
}
#endif

void coop_voice_audio_options(void) {
#if defined(__ANDROID__)
    int state = voice_command(VOICE_STATE);
    opt_section("Voice chat");
    bool enabled = (state & 1) != 0;
    if (opt_toggle("Voice on when joining", &enabled, false,
                   "Start listening automatically in co-op rooms. The microphone starts off."))
        voice_command(VOICE_AUTO, -1, enabled);
    const char *modes[] = {"Hold to talk", "Open microphone"};
    int mode = (state & 16) ? 1 : 0;
    if (opt_choice("Microphone mode", &mode, modes, 2, 0,
                   "Hold the touch button to speak, or enable the open mic from the player list. The mic starts off in every room."))
        voice_command(VOICE_MODE, -1, mode);
    float volume = (float)(state >> 8);
    if (opt_slider("Voice volume", &volume, 0, 100, 5, 80, "%g%%",
                   "The volume of other players in co-op."))
        voice_command(VOICE_VOLUME, -1, (int)volume);
    if (opt_button("Microphone test", "Hold to record a short sample, then play it on this device.", "Open"))
        open_voice_dialog("showCoopVoiceTest");
#endif
}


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
    bool map_players = !g_settings.coop_map_off;
    if (opt_toggle("Players on the map", &map_players, true,
                   "Shows the other players as arrows on the minimap and the map. While one is on your map, a hidden star is "
                   "kept in the game's map data, so a save made then holds it; it is removed at the next co-op session.")) {
        g_settings.coop_map_off = !map_players;
        settings_save();
    }
    {   // (ENEMYHP, coop_enemies.inc) the host's choice; a guest sees the host's and can't change it
        static const int pcts[] = {0, 25, 50, 75, 100, 150, 200};
        static const char *const names[] = {"Off", "+25%", "+50%", "+75%", "+100%", "+150%", "+200%"};
        const int n = (int)(sizeof pcts / sizeof *pcts);
        bool guest = coop_net_on() && !coop_net_is_host();
        int shown = guest && coop_net_enemy_hp() >= 0 ? coop_net_enemy_hp() : g_settings.coop_enemyhp, idx = 0;
        for (int i = 1; i < n; i++)
            if (abs(pcts[i] - shown) < abs(pcts[idx] - shown)) idx = i;
        if (guest) opt_disable_next();
        if (opt_choice("Enemy life", &idx, names, n, 2,
                       "Shared enemies get this much more life for each player after the first (+50%: 2 players 1.5x, 4 "
                       "players 2.5x). The host's choice is used by everyone in the room.", false) && !guest) {
            g_settings.coop_enemyhp = pcts[idx];
            settings_save();
        }
    }
    opt_group_end();

    bool on = coop_net_on();
    if (!on && coop_net_was_removed()) { g_joining = false; say("The host removed you from the room."); }
    if (g_joining && !on && !coop_session_active()) {  // a guest's network stopped: refused (the nickname) or the start failed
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
    } else if (coop_session_active()) {  // (in the host's world, the network not up yet)
        coop_menu_leave();
        CoopSessionStatus ses;
        coop_session_status(&ses);
        session_banner(ses);
        session_leave_button(ses);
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
        ImGui::PushID("pc_join");
        pc_section();
        ImGui::PopID();
    }
    opt_end();
}
