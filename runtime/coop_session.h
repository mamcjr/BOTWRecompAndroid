// Co-op sessions: a guest plays in the host's world with the own Link (the saves: coop_save.h; the bytes: coop_xfer.inc).
//
//   coop/session/       the session's save folder (what the game mounts as its save while in it)
//   coop/session.ini    where it was entered from (the network rejoins by it), and its state
//   coop/save_table.bin the save format, from the player's own game (a cache)
// (with LARECOMP_SAVE_DIR set by a test, the first two are in <LARECOMP_SAVE_DIR>.coop)
//
// Entering: the guest asks, the host's newest save comes over the network, a session save is made of it and the guest's own
// (which is only read), and the game reboots into it. Leaving: the game reboots, what the Link earned goes into the guest's
// own save (coop_save_session_leave), and that is mounted again. A session that was not left (the app was killed in it) is
// left at the next start, before the game mounts a save; one that cannot be merged stays in its folder, is tried again at
// each start, and the game starts on the player's own save meanwhile.
// LARECOMP_COOP_SESSION_AUTO=1: a guest enters the host's world by itself once connected (once a run);
// LARECOMP_COOP_SESSION_LEAVE=<seconds>: ... and leaves after that long in it. (scripted tests)
#ifndef COOP_SESSION_H
#define COOP_SESSION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "coop_net.h"
#include "coop_save.h"

#ifdef __cplusplus
extern "C" {
#endif

// main.c boot(): no game thread runs, the settings are loaded. Decides which save this boot mounts.
void coop_session_boot(void);
// fs.c: the folder whose save_0 is the game's save this boot (NULL: the player's own)
const char *coop_session_save_dir(void);
bool coop_session_active(void);  // this boot plays in another player's world

enum { COOP_SES_OFF, COOP_SES_ASKING, COOP_SES_DOWNLOADING, COOP_SES_PREPARING, COOP_SES_READY, COOP_SES_IN, COOP_SES_LEAVING };
enum { COOP_SES_E_NONE, COOP_SES_E_NOT_CONNECTED, COOP_SES_E_NO_ANSWER, COOP_SES_E_LOST, COOP_SES_E_HOST_NO_SAVE,
       COOP_SES_E_HOST_IN_SESSION, COOP_SES_E_HOST_ERROR, COOP_SES_E_HOST_PLACE, COOP_SES_E_OWN_SAVE, COOP_SES_E_DAMAGED,
       COOP_SES_E_GAME_FILES, COOP_SES_E_DISK, COOP_SES_E_OTHER, COOP_SES_E_COUNT };
typedef struct {
    int state;       // COOP_SES_*
    int error;       // COOP_SES_E_*: why entering failed (state OFF)
    int percent;     // DOWNLOADING
    char host[COOP_NAME_LEN];  // whose world ("" unknown)
    bool connected;  // the host is heard
    bool waiting;    // (ASKING) the host isn't in its world yet: asked once it is
} CoopSessionStatus;
void coop_session_status(CoopSessionStatus *out);
bool coop_session_enter(void);   // a connected guest: the host's world (false: not now, see the error)
void coop_session_cancel(void);  // while it downloads
// A guest whose host is not in its world yet (its title or loading screen) waits on its own title screen: the game does
// not get A and + then (hle/input.c), and a notice says why (ui/coop_draw.mm). Any thread.
bool coop_session_hold(void);
void coop_session_leave(void);   // back to the own world (reboots once the game's save is written)

// What to tell the player once (a toast): seq grows with each
enum { COOP_SES_N_NONE, COOP_SES_N_ENTERED, COOP_SES_N_LEFT, COOP_SES_N_LEFT_SAME, COOP_SES_N_KEPT, COOP_SES_N_FAILED, COOP_SES_N_HOST_LOST,
       COOP_SES_N_COUNT };
typedef struct { unsigned seq; int kind; char host[COOP_NAME_LEN]; } CoopSessionNotice;
void coop_session_notice(CoopSessionNotice *out);

// ------------------------------------------------------------------ the world's flags (coop_share.inc, game thread)
// The guests in the host's world get every world flag that turns on in it, wherever they are, and all since the save they
// came with: the host keeps a journal, sent as COOP_EV_WORLD with area 0 ("set it, no items").
// Host: a world flag turned on here (src 0), or was taken from guest src
void coop_session_world_flag(const CoopEvWorld *w, int src);
// An event that was not shared by distance: only its flag is to be set here. (Guest: the host's journal. Host: from a guest
// who plays in this world.)
bool coop_session_flag_only(const CoopEvWorld *w, int origin);
// A guest's flag of its own Link (the paraglider, the Slate's runes...): never sent as the world's
bool coop_session_own_flag(const char *flag);

// ------------------------------------------------------------------ tests (and the parts they share with the app)
// A game_data.sav without its flag hashes (both sides have them in the table), and back. malloc'd; NULL: not such a save.
uint8_t *coop_session_strip(const CoopSaveTable *t, const uint8_t *d, size_t n, size_t *out_n);
uint8_t *coop_session_unstrip(const CoopSaveTable *t, const uint8_t *d, size_t n, size_t *out_n);
void coop_session_paths(const char *own_root, const char *base, const char *table);  // instead of the app's folders
void coop_session_tick(void);  // one turn of the worker (the app runs a thread of it)
void coop_session_start(void);  // that thread (once)

// What the rest of the runtime gives it (the bot has its own)
bool fs_save_lock(void);    // services/fs.c: the save can't change until fs_save_unlock; false: it is being written now
void fs_save_unlock(void);
bool fs_save_pending(void);
int fs_save_slot(void);     // the slot the game loaded or saved last in this boot (-1 none)
uint32_t fs_save_commits(uint64_t *ns);  // how many times game_data.sav was written and committed, when last
uint32_t fs_save_loads(void);
uint8_t *fs_romfs_original(const char *path, size_t *size);
void rt_request_reboot(int kind);
int rt_game_version(void);
bool rt_coop_wanted(void);
bool rt_coop_save_loaded(void);   // coop.c: our Link is in a world (with the co-op prepared at this boot; the network on or off)
uint64_t rt_coop_world_ns(void);  // coop.c: when our Link was last in a world (0: not in this boot)

#ifdef __cplusplus
}
#endif
#endif
