// Controller input: SDL keyboard/gamepad -> nn::hid Npad state.
//
// Both go through the player's bindings (runtime/hle/bindings.c, defaults there: keyboard WASD left stick, arrows
// d-pad, K/J/L/I = A/B/X/Y, Q/E = L/R, 1/3 = ZL/ZR, Enter / Backspace = Plus / Minus, numpad 8/4/5/6 right stick;
// controller by position, Switch A = east).
#include <SDL3/SDL.h>
#include <ctype.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"
#include "../nvn/nvn.h"
#include "../nvn/renderer.h"
#include "../settings.h"
#include "../input_bind.h"
#include "../ui/menu.h"

enum {
    BTN_A = 0, BTN_B, BTN_X, BTN_Y, BTN_LSTICK, BTN_RSTICK, BTN_L, BTN_R, BTN_ZL, BTN_ZR, BTN_PLUS, BTN_MINUS,
    BTN_LEFT, BTN_UP, BTN_RIGHT, BTN_DOWN
};

_Static_assert(BTN_DOWN == BIND_DOWN && BTN_ZL == BIND_ZL, "bindings follow the button bits");

static _Atomic uint64_t key_buttons, pad_buttons;
static _Atomic int32_t key_lx, key_ly, key_rx, key_ry, pad_lx, pad_ly, pad_rx, pad_ry;
static uint8_t keys_down[SDL_SCANCODE_COUNT];
// Every connected controller is open and read together (a phone may list a built-in device as a gamepad before the
// player's own: reading only the first one left the real controller unread); pad: the first, for the button prompts.
#define MAX_PADS 8
static SDL_Gamepad *pads[MAX_PADS], *pad;
static int npads;
static _Atomic int64_t sampling;

// Host keys / buttons held by a test script (LARECOMP_HOST_INPUT, input_frame): they go through the bindings
static uint8_t test_keys[SDL_SCANCODE_COUNT];
static _Atomic uint32_t test_pad;
static _Atomic int32_t test_lx, test_ly;  // (a resting stick's drift: "lstick" in LARECOMP_HOST_INPUT)
static bool host_test;  // (then a real controller is left out: the player's own pad must not spoil the test)

static int held_key(int sc) { return sc > 0 && sc < SDL_SCANCODE_COUNT && (keys_down[sc] || test_keys[sc]); }

// Through the bindings (runtime/hle/bindings.c: g_bind_key), read on every key event, so a rebind applies at once.
static void recompute_keyboard(void) {
    uint64_t b = 0;
    for (int i = 0; i < BIND_PAD_COUNT; i++)
        if (held_key(g_bind_key[i])) b |= 1ull << i;
    key_buttons = b;
    key_lx = (held_key(g_bind_key[BIND_LS_RIGHT]) - held_key(g_bind_key[BIND_LS_LEFT])) * 32767;
    key_ly = (held_key(g_bind_key[BIND_LS_UP]) - held_key(g_bind_key[BIND_LS_DOWN])) * 32767;
    key_rx = (held_key(g_bind_key[BIND_RS_RIGHT]) - held_key(g_bind_key[BIND_RS_LEFT])) * 32767;
    key_ry = (held_key(g_bind_key[BIND_RS_UP]) - held_key(g_bind_key[BIND_RS_DOWN])) * 32767;
}

// Controller buttons (and the triggers as buttons) -> Switch buttons through g_bind_pad; the sticks stay the sticks.
static void recompute_pad(void) {
    uint32_t host = test_pad;
    for (int p = 0; p < npads && !host_test; p++) {
        for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT; i++)
            if (SDL_GetGamepadButton(pads[p], (SDL_GamepadButton)i)) host |= 1u << i;
        if (SDL_GetGamepadAxis(pads[p], SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 16000) host |= 1u << PADB_LTRIGGER;
        if (SDL_GetGamepadAxis(pads[p], SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 16000) host |= 1u << PADB_RTRIGGER;
    }
    uint64_t b = 0;
    for (int i = 0; i < BIND_PAD_COUNT; i++)
        if (g_bind_pad[i] >= 0 && g_bind_pad[i] < PADB_HOST_COUNT && (host >> g_bind_pad[i] & 1)) b |= 1ull << i;
    {   // LARECOMP_LOG_PAD=1 (debugging a controller): the host buttons (SDL_GamepadButton bits) and what they become
        static int log_pad = -1;
        static uint32_t last_host;
        if (log_pad < 0) log_pad = getenv("LARECOMP_LOG_PAD") != NULL;
        if (log_pad && host != last_host) LOG("[input] pad host %#x -> switch %#llx\n", host, (unsigned long long)b);
        last_host = host;
    }
    pad_buttons = b;
    if (!npads || host_test) { pad_lx = test_lx, pad_ly = test_ly, pad_rx = pad_ry = 0; return; }
    int32_t ax[4] = {0};  // each stick axis: the controller holding it furthest
    for (int p = 0; p < npads; p++) {
        int32_t v[4] = {SDL_GetGamepadAxis(pads[p], SDL_GAMEPAD_AXIS_LEFTX), -SDL_GetGamepadAxis(pads[p], SDL_GAMEPAD_AXIS_LEFTY),
                        SDL_GetGamepadAxis(pads[p], SDL_GAMEPAD_AXIS_RIGHTX), -SDL_GetGamepadAxis(pads[p], SDL_GAMEPAD_AXIS_RIGHTY)};
        for (int i = 0; i < 4; i++) if (abs(v[i]) > abs(ax[i])) ax[i] = v[i];
    }
    // Settings > Controls' dead zone: each stick's position inside it is centre, and past it the travel is stretched
    // back to full (round: a diagonal keeps its angle), so a worn stick's drift doesn't walk Link or turn the camera.
    // Never under 8%, as the Switch's own sticks report a centred one as exactly 0: a stick resting a step off centre
    // (GameSir X4: 128 of 0-255) read as a held right stick, and the game turned the motion aim off (#149 #175 #78)
    float dz = fmaxf(g_settings.stick_deadzone, 0.08f);
    for (int s = 0; dz > 0 && s < 2; s++) {
        float x = ax[2 * s] / 32767.0f, y = ax[2 * s + 1] / 32767.0f, m = sqrtf(x * x + y * y);
        float t = m <= dz ? 0 : fminf((m - dz) / (1 - dz), 1);
        // Settings > Controls' anti dead zone: past the dead zone the stick starts at that share of the travel instead
        // of 0 (and the rest is stretched to full), for a game that ignores small stick movements; the angle is kept
        if (t > 0 && g_settings.stick_anti_deadzone > 0) t = g_settings.stick_anti_deadzone + t * (1 - g_settings.stick_anti_deadzone);
        float k = m > 0 ? t / m : 0;
        ax[2 * s] = (int32_t)(x * k * 32767), ax[2 * s + 1] = (int32_t)(y * k * 32767);
    }
    pad_lx = ax[0], pad_ly = ax[1], pad_rx = ax[2], pad_ry = ax[3];
    {   // LARECOMP_LOG_PAD=1: the left stick too, when it moves by more than ~1/8
        static int log_axes = -1;
        static int32_t llx, lly;
        if (log_axes < 0) log_axes = getenv("LARECOMP_LOG_PAD") != NULL;
        if (log_axes && (abs(pad_lx - llx) > 4096 || abs(pad_ly - lly) > 4096)) {
            LOG("[input] pad left stick %d %d\n", (int)pad_lx, (int)pad_ly);
            llx = pad_lx, lly = pad_ly;
        }
    }
}

// Forget held keys (the menu took focus); the gamepad is re-read on its next event.
void input_reset(void) {
    memset(keys_down, 0, sizeof keys_down);
    recompute_keyboard();
}

volatile int g_debug_frame_request;  // F9: dump the next frame's passes (build/pass_*.png) + draw log

// Events a test pushes (LARECOMP_HOST_INPUT type: / sdlkey: / sdlpad:) carry this device id: they go the whole way, menu first.
#define TEST_DEVICE 0x7E57u
static bool test_event(const SDL_Event *e) {
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: return e->key.which == TEST_DEVICE;
    case SDL_EVENT_TEXT_INPUT: return e->text.windowID == TEST_DEVICE;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP: return e->gbutton.which == TEST_DEVICE;
    default: return false;
    }
}

// Scripted test runs ignore the user's own input (a key or stick touched while a test drives Link spoils it):
// LARECOMP_NO_USER_INPUT=1, on by default whenever LARECOMP_INPUT is set
// (or LARECOMP_HOST_INPUT / LARECOMP_BIND_TEST; LARECOMP_NO_USER_INPUT=0 lets it through again).
bool input_user_blocked(const SDL_Event *e) {
    static int on = -1;
    if (on < 0) {
        const char *v = getenv("LARECOMP_NO_USER_INPUT");
        on = v ? atoi(v) != 0 : (getenv("LARECOMP_INPUT") || getenv("LARECOMP_HOST_INPUT") || getenv("LARECOMP_BIND_TEST"));
        if (on) LOG("[input] scripted run: keyboard, mouse and controllers ignored\n");
    }
    if (!on) return false;
    if (test_event(e)) return false;  // (LARECOMP_HOST_INPUT type: / sdlkey: / sdlpad: - the test's own presses)
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: case SDL_EVENT_TEXT_INPUT: case SDL_EVENT_TEXT_EDITING:
    case SDL_EVENT_MOUSE_MOTION: case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_WHEEL:
    case SDL_EVENT_GAMEPAD_ADDED: case SDL_EVENT_GAMEPAD_AXIS_MOTION: case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: case SDL_EVENT_JOYSTICK_ADDED: case SDL_EVENT_JOYSTICK_AXIS_MOTION:
    case SDL_EVENT_JOYSTICK_BUTTON_DOWN: case SDL_EVENT_JOYSTICK_BUTTON_UP:
        return true;
    default:
        return false;
    }
}

// Controller family for the button prompts (runtime/nvn/texpatch.c): 0 Nintendo / other / none, 1 Xbox, 2 PlayStation.
// LARECOMP_PAD_TYPE=xbox|playstation|nintendo pretends one is attached (tests).
static _Atomic int pad_family;
static void note_family(void) {
    int f = 0;
    if (pad) switch (SDL_GetGamepadType(pad)) {
        case SDL_GAMEPAD_TYPE_XBOX360: case SDL_GAMEPAD_TYPE_XBOXONE: f = 1; break;
        case SDL_GAMEPAD_TYPE_PS3: case SDL_GAMEPAD_TYPE_PS4: case SDL_GAMEPAD_TYPE_PS5: f = 2; break;
        default: break;
    }
    if (f != pad_family) LOG("[input] button prompts: %s controller\n", f == 1 ? "Xbox" : f == 2 ? "PlayStation" : "Nintendo / other");
    pad_family = f;
}
int input_pad_family(void) {
    static int env = -2;
    if (env == -2) {
        const char *e = getenv("LARECOMP_PAD_TYPE");
        env = !e ? -1 : !strcmp(e, "xbox") ? 1 : !strcmp(e, "playstation") || !strcmp(e, "ps") ? 2 : 0;
    }
    return env >= 0 ? env : pad_family;
}

// A gamepad with no axis at all isn't a controller to play with: a phone's fingerprint sensor can register one (the
// OnePlus 7 Pro's "gf_input": navigation keys and a BTN_EAST, so Android and SDL call it a gamepad, and the touch
// controls never showed, #477). Such a device is left out wherever the app asks whether a controller is connected (the
// touch controls, the Controls tab, the start screen's navigation, the pads the game reads). LARECOMP_PAD_ANY=1: every
// gamepad counts, as before. The answer is kept per id (SDL gives a reconnected device a new one).
bool input_pad_usable(uint32_t id) {
    static int any = -1;
    if (any < 0) any = getenv("LARECOMP_PAD_ANY") && atoi(getenv("LARECOMP_PAD_ANY"));
    if (any) return true;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static struct { uint32_t id; bool usable; } seen[16];
    static unsigned nseen;
    pthread_mutex_lock(&lock);
    for (unsigned i = 0; i < nseen && i < 16; i++)
        if (seen[i].id == id) { bool u = seen[i].usable; pthread_mutex_unlock(&lock); return u; }
    pthread_mutex_unlock(&lock);
    SDL_Gamepad *g = SDL_OpenGamepad((SDL_JoystickID)id);  // (counted: closing it leaves another opener's open)
    int axes = g ? SDL_GetNumJoystickAxes(SDL_GetGamepadJoystick(g)) : -1;
    bool usable = axes != 0;  // (one that can't be opened: as before)
    if (!usable) LOG("[input] gamepad %u: %s has no axes - not a controller, left out (LARECOMP_PAD_ANY=1: counted)\n",
                     (unsigned)id, SDL_GetGamepadName(g) ? SDL_GetGamepadName(g) : "(unnamed)");
    if (g) SDL_CloseGamepad(g);
    pthread_mutex_lock(&lock);
    seen[nseen++ % 16].id = id, seen[(nseen - 1) % 16].usable = usable;
    pthread_mutex_unlock(&lock);
    return usable;
}
uint32_t input_pad_first(void) {
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    uint32_t first = 0;
    for (int i = 0; ids && i < n && !first; i++) if (input_pad_usable(ids[i])) first = ids[i];
    SDL_free(ids);
    return first;
}
bool input_pad_present(void) { return input_pad_first() != 0; }

static void pad_open(SDL_JoystickID id) {
    for (int p = 0; p < npads; p++) if (SDL_GetGamepadID(pads[p]) == id) return;
    if (npads == MAX_PADS || !input_pad_usable(id)) return;
    SDL_Gamepad *g = SDL_OpenGamepad(id);
    if (!g) { LOG("[input] gamepad %u: %s\n", (unsigned)id, SDL_GetError()); return; }
    pads[npads++] = g;
    pad = pads[0];
    LOG("[input] gamepad %u: %s (type %d, %d open)\n", (unsigned)id, SDL_GetGamepadName(g), (int)SDL_GetGamepadType(g), npads);
    {   // what a report needs for a pad that misbehaves (#370): the ids and the mapping SDL took, button by button
        SDL_Joystick *j = SDL_GetGamepadJoystick(g);
        char *map = SDL_GetGamepadMapping(g);
        LOG("[input] gamepad %u: %04x:%04x, %d buttons, %d axes, %d hats; mapping %s\n", (unsigned)id, SDL_GetGamepadVendor(g),
            SDL_GetGamepadProduct(g), SDL_GetNumJoystickButtons(j), SDL_GetNumJoystickAxes(j), SDL_GetNumJoystickHats(j), map ? map : "(none)");
        SDL_free(map);
    }
    note_family();
    extern void motion_pad_opened(SDL_Gamepad *g);  // (runtime/hle/motion.c: its gyroscope, if it has one)
    motion_pad_opened(g);
}
static void pad_close(SDL_JoystickID id) {
    for (int p = 0; p < npads; p++)
        if (SDL_GetGamepadID(pads[p]) == id) {
            SDL_Gamepad *closing = pads[p];
            if (SDL_GamepadHasSensor(closing, SDL_SENSOR_GYRO)) SDL_SetGamepadSensorEnabled(closing, SDL_SENSOR_GYRO, false);
            if (SDL_GamepadHasSensor(closing, SDL_SENSOR_ACCEL)) SDL_SetGamepadSensorEnabled(closing, SDL_SENSOR_ACCEL, false);
            SDL_CloseGamepad(closing);
            extern void motion_pad_closed(SDL_JoystickID id);  // (runtime/hle/motion.c)
            motion_pad_closed(id);
            pads[p] = pads[--npads];
            break;
        }
    pad = npads ? pads[0] : NULL;
    note_family();
}

// ---- vibration: what the game sends its two motors (services/hid_set.c, SendVibrationValue(s), on the game's thread)
// becomes the open controllers' rumble, applied on this thread (input_rumble_apply, once a frame from the event loop:
// the pads are opened and closed here). The left device drives the low-frequency (strong) motor, the right one the
// high-frequency motor, each at the stronger of its two bands; Controls > Vibration scales it (0: off). Every rumble
// lasts 150 ms and is renewed while the game keeps sending, so a stalled game doesn't leave a motor running; nothing
// for 200 ms counts as stopped.
static _Atomic uint32_t rumble_level[2];  // left, right: 0..65535
static _Atomic uint64_t rumble_ns;        // when the game last sent one (SDL_GetTicksNS)
void input_rumble_set(uint32_t handle, const float *v) {
    float a = v[0] > v[2] ? v[0] : v[2];
    if (!(a > 0)) a = 0;  // (and NaN)
    if (a > 1) a = 1;
    // A hit sends ~0.11 (low band): felt on the Switch's motors, but a phone's or a controller's at 11% is next to
    // nothing. The square root for what's felt (0.11 -> 0.33); under 0.02 none - the game sends ~0.005 at rest.
    float felt = a < 0.02f ? 0.0f : sqrtf(a);
    atomic_store(&rumble_level[handle & 1], (uint32_t)(felt * 65535.0f));
    atomic_store(&rumble_ns, SDL_GetTicksNS());
    static int logged;
    if (a > 0 && !logged++) LOG("[input] vibration from the game (handle %#x: low %.2f at %.0f Hz, high %.2f at %.0f Hz)\n", handle,
                                v[0], v[1], v[2], v[3]);
    {   // the strongest of each second the game vibrated in, the first 40 (what a hit or an explosion sends)
        static uint64_t win;
        static float peak, peak_v[4];
        static uint32_t peak_h, nwin;
        uint64_t now = SDL_GetTicksNS();
        if (a > peak) peak = a, peak_h = handle, memcpy(peak_v, v, sizeof peak_v);
        if (!win) win = now;
        if (now - win >= 1000000000ull) {
            if (peak >= 0.02f && nwin++ < 40)
                LOG("[input] vibration peak %.2f (handle %#x: low %.2f at %.0f Hz, high %.2f at %.0f Hz)\n", peak, peak_h,
                    peak_v[0], peak_v[1], peak_v[2], peak_v[3]);
            peak = 0, win = now;
        }
    }
}
// Controllers whose motors Android exposes (SDL's rumble capability: a Bluetooth GameSir X4A, for one, has none there):
// they get it; with none of them, the phone's own motor when Controls > "Phone's motor" is on (off by default: it costs
// battery and buzzes the hands holding the phone) - also the built-in controls of handhelds that only vibrate that way.
void input_rumble_apply(void) {
    uint64_t now = SDL_GetTicksNS();
#ifdef __ANDROID__
    int pct = g_settings.vibration;
    bool phone = g_settings.vibration_phone;
#else
    int pct = 100;
    bool phone = false;
#endif
    uint32_t l = atomic_load(&rumble_level[0]), r = atomic_load(&rumble_level[1]);
    if (now - atomic_load(&rumble_ns) > 200000000ull) l = r = 0;
    l = (uint32_t)((uint64_t)l * (uint32_t)pct / 100), r = (uint32_t)((uint64_t)r * (uint32_t)pct / 100);
    int motors = 0;
    for (int p = 0; p < npads; p++)
        if (SDL_GetBooleanProperty(SDL_GetGamepadProperties(pads[p]), SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false)) motors++;
    static uint32_t last_l, last_r;
    static uint64_t last_sent;
    static bool last_phone;
    bool to_phone = !motors && phone;
    if (l | r) {  // (where it goes, each time that changes: the log tells a player's "it doesn't vibrate" apart)
        static int last_where = -1;
        int where = motors ? 1 : to_phone ? 2 : !npads ? 3 : 4;
        if (where != last_where) {
            last_where = where;
            static const char *const name[] = {"", "the controllers' motors", "the phone's motor",
                                               "nowhere: no controller, and Controls > \"Phone's motor\" is off",
                                               "nowhere: the controller shows Android no motor, and Controls > \"Phone's motor\" is off"};
            LOG("[input] vibration (%u, %u of 65535) to %s\n", (unsigned)l, (unsigned)r, name[where]);
        }
    }
    if (l == last_l && r == last_r && to_phone == last_phone && (!(l | r) || now - last_sent < 80000000ull)) return;
    if ((l | r) && (last_l | last_r) && to_phone == last_phone && now - last_sent < 40000000ull) return;  // (a change: 40 ms apart)
    if (motors) {
        for (int p = 0; p < npads; p++) SDL_RumbleGamepad(pads[p], (Uint16)l, (Uint16)r, (l | r) ? 150 : 0);
    }
#ifdef __ANDROID__
    extern void plat_vibrate(int amplitude, int ms);
    if (to_phone) plat_vibrate((int)((l > r ? l : r) * 255 / 65535), (l | r) ? 150 : 0);
    else if (last_phone && (last_l | last_r)) plat_vibrate(0, 0);  // (moved to a controller: the phone's stops)
#endif
    last_l = l, last_r = r, last_sent = now, last_phone = to_phone;
}

// ---- Controllers SDL has no gamepad mapping for (#370): the activity reads their Android key and motion events
// (BOTWRecompAndroidActivity.dispatchKeyEvent / dispatchGenericMotionEvent, Android's standard BUTTON_* and AXIS_*
// layout) and hands them here. Each gets a virtual SDL gamepad in the standard layout, so the rest of the app (the
// game's pad state, the menus, the touch controls hiding, the bindings) treats it like any other controller. A device
// SDL itself maps as a gamepad (the same vendor and product, or the same name without ids) is never taken: no feed twice.
#define MAX_RAW 4
static struct RawPad {
    int dev;                // Android's device id (0 with no joystick: the slot is free)
    SDL_JoystickID id;
    SDL_Joystick *joy;
    uint32_t keys;          // SDL_GamepadButton bits held by key events (the D-pad's keys too)
    uint32_t hat;           // the D-pad by the hat axes, same bits
    float axis[6];          // SDL_GamepadAxis order; triggers 0..1
    uint8_t trig_key[2];    // L2 / R2 as keys
} raw_pads[MAX_RAW];
static pthread_mutex_t raw_lock = PTHREAD_MUTEX_INITIALIZER;

static bool sdl_maps_pad(int vendor, int product, const char *name) {
    bool owned = false;
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    for (int i = 0; ids && i < n && !owned; i++) {
        if (SDL_IsJoystickVirtual(ids[i])) continue;
        if (vendor || product) owned = SDL_GetGamepadVendorForID(ids[i]) == vendor && SDL_GetGamepadProductForID(ids[i]) == product;
        else {
            const char *nm = SDL_GetGamepadNameForID(ids[i]);
            owned = nm && name && !strcmp(nm, name);
        }
    }
    SDL_free(ids);
    return owned;
}

static void raw_drop(struct RawPad *p) {
    LOG("[input] Android controller %d: no longer read directly\n", p->dev);
    SDL_JoystickID id = p->id;
    if (p->joy) SDL_CloseJoystick(p->joy);
    SDL_DetachVirtualJoystick(id);
    memset(p, 0, sizeof *p);
}

// The Android device `dev` (a gamepad or joystick to Android): 1 when it is read directly now (a virtual gamepad stands
// for it), 0 when SDL has it as a gamepad or can't be asked yet. Asked again every few seconds: SDL may take the device
// up late (or lose it), and the answer follows.
int input_raw_pad_attach(int dev, int vendor, int product, const char *name) {
    if (!dev) return 0;
    pthread_mutex_lock(&raw_lock);
    struct RawPad *have = NULL, *spare = NULL;
    for (int i = 0; i < MAX_RAW; i++) {
        if (raw_pads[i].dev == dev) have = &raw_pads[i];
        else if (!raw_pads[i].dev && !spare) spare = &raw_pads[i];
    }
    int r = 0;
    if (!SDL_WasInit(SDL_INIT_JOYSTICK)) {
        r = have != NULL;
    } else if (sdl_maps_pad(vendor, product, name)) {
        if (have) raw_drop(have);
    } else if (have) {
        r = 1;
    } else if (spare) {
        SDL_VirtualJoystickDesc d;
        SDL_INIT_INTERFACE(&d);
        char label[96];
        snprintf(label, sizeof label, "%s", name && *name ? name : "Android controller");
        d.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        d.vendor_id = (Uint16)vendor, d.product_id = (Uint16)product;
        d.naxes = SDL_GAMEPAD_AXIS_COUNT;                 // the standard layout: buttons and axes in SDL's own order
        d.nbuttons = SDL_GAMEPAD_BUTTON_DPAD_RIGHT + 1;
        d.name = label;
        SDL_JoystickID id = SDL_AttachVirtualJoystick(&d);
        SDL_Joystick *joy = id ? SDL_OpenJoystick(id) : NULL;
        if (!joy) {
            LOG("[input] Android controller %d (%s): no virtual gamepad: %s\n", dev, label, SDL_GetError());
            if (id) SDL_DetachVirtualJoystick(id);
        } else {
            memset(spare, 0, sizeof *spare);
            spare->dev = dev, spare->id = id, spare->joy = joy;
            LOG("[input] Android controller %d: %s (%04x:%04x) has no gamepad mapping in SDL - read from Android's own input events\n",
                dev, label, vendor, product);
            r = 1;
        }
    }
    pthread_mutex_unlock(&raw_lock);
    return r;
}

void input_raw_pad_detach(int dev) {
    pthread_mutex_lock(&raw_lock);
    for (int i = 0; i < MAX_RAW; i++)
        if (raw_pads[i].dev == dev) raw_drop(&raw_pads[i]);
    pthread_mutex_unlock(&raw_lock);
}

static Sint16 raw_stick(float v) { return (Sint16)(fmaxf(-1.0f, fminf(v, 1.0f)) * 32767.0f); }

// Everything held, onto the virtual gamepad (raw_lock held)
static void raw_apply(struct RawPad *p) {
    uint32_t b = p->keys | p->hat;
    for (int i = 0; i <= SDL_GAMEPAD_BUTTON_DPAD_RIGHT; i++) SDL_SetJoystickVirtualButton(p->joy, i, (b >> i & 1) != 0);
    for (int a = 0; a < 6; a++) {
        float v = p->axis[a];
        if (a >= SDL_GAMEPAD_AXIS_LEFT_TRIGGER) {   // triggers rest at the minimum: 0..1 over the whole range
            if (p->trig_key[a - SDL_GAMEPAD_AXIS_LEFT_TRIGGER]) v = 1.0f;
            SDL_SetJoystickVirtualAxis(p->joy, a, (Sint16)(fmaxf(0.0f, fminf(v, 1.0f)) * 65535.0f - 32768.0f));
        } else {
            SDL_SetJoystickVirtualAxis(p->joy, a, raw_stick(v));
        }
    }
}

// An Android key of a gamepad (KeyEvent.KEYCODE_*): true when it is one the pad's layout has
bool input_raw_pad_key(int dev, int keycode, bool down) {
    int bit = -1, trig = -1;
    switch (keycode) {
    case 96: bit = SDL_GAMEPAD_BUTTON_SOUTH; break;           // BUTTON_A
    case 97: bit = SDL_GAMEPAD_BUTTON_EAST; break;            // BUTTON_B
    case 99: bit = SDL_GAMEPAD_BUTTON_WEST; break;            // BUTTON_X
    case 100: bit = SDL_GAMEPAD_BUTTON_NORTH; break;          // BUTTON_Y
    case 102: bit = SDL_GAMEPAD_BUTTON_LEFT_SHOULDER; break;  // BUTTON_L1
    case 103: bit = SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER; break; // BUTTON_R1
    case 104: trig = 0; break;                                // BUTTON_L2
    case 105: trig = 1; break;                                // BUTTON_R2
    case 106: bit = SDL_GAMEPAD_BUTTON_LEFT_STICK; break;     // BUTTON_THUMBL
    case 107: bit = SDL_GAMEPAD_BUTTON_RIGHT_STICK; break;    // BUTTON_THUMBR
    case 108: bit = SDL_GAMEPAD_BUTTON_START; break;          // BUTTON_START
    case 109: bit = SDL_GAMEPAD_BUTTON_BACK; break;           // BUTTON_SELECT
    case 110: bit = SDL_GAMEPAD_BUTTON_GUIDE; break;          // BUTTON_MODE
    case 19: bit = SDL_GAMEPAD_BUTTON_DPAD_UP; break;         // DPAD_UP
    case 20: bit = SDL_GAMEPAD_BUTTON_DPAD_DOWN; break;
    case 21: bit = SDL_GAMEPAD_BUTTON_DPAD_LEFT; break;
    case 22: bit = SDL_GAMEPAD_BUTTON_DPAD_RIGHT; break;
    default: return false;
    }
    bool took = false;
    pthread_mutex_lock(&raw_lock);
    for (int i = 0; i < MAX_RAW; i++) {
        struct RawPad *p = &raw_pads[i];
        if (p->dev != dev || !p->joy) continue;
        if (bit >= 0) {
            uint32_t mask = 1u << bit;
            uint32_t next = down ? p->keys | mask : p->keys & ~mask;
            if (next != p->keys) p->keys = next, raw_apply(p);
        } else if (p->trig_key[trig] != down) {
            p->trig_key[trig] = down;
            raw_apply(p);
        }
        took = true;
    }
    pthread_mutex_unlock(&raw_lock);
    return took;
}

// The pad's axes as the activity read them: the sticks -1..1 (up is negative, as Android has it), the triggers 0..1, the
// hat -1, 0, 1 (up is negative)
void input_raw_pad_axes(int dev, float lx, float ly, float rx, float ry, float lt, float rt, float hx, float hy) {
    pthread_mutex_lock(&raw_lock);
    for (int i = 0; i < MAX_RAW; i++) {
        struct RawPad *p = &raw_pads[i];
        if (p->dev != dev || !p->joy) continue;
        // SDL's sticks: down is positive too. Android can resend an unchanged
        // motion snapshot; don't push identical state through the virtual SDL pad.
        float axes[SDL_GAMEPAD_AXIS_COUNT] = {lx, ly, rx, ry, lt, rt};
        uint32_t hat = (hx < -0.5f ? 1u << SDL_GAMEPAD_BUTTON_DPAD_LEFT : 0) | (hx > 0.5f ? 1u << SDL_GAMEPAD_BUTTON_DPAD_RIGHT : 0) |
                       (hy < -0.5f ? 1u << SDL_GAMEPAD_BUTTON_DPAD_UP : 0) | (hy > 0.5f ? 1u << SDL_GAMEPAD_BUTTON_DPAD_DOWN : 0);
        bool changed = p->hat != hat;
        p->hat = hat;
        for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT; a++) {
            if (p->axis[a] != axes[a]) changed = true;
            p->axis[a] = axes[a];
        }
        if (changed) raw_apply(p);
    }
    pthread_mutex_unlock(&raw_lock);
}

void input_handle_event(const SDL_Event *e) {
    static bool scanned;  // pads present at startup: their ADDED event may have gone to the start screen's loop
    if (!scanned) {
        scanned = true;
        int n = 0;
        SDL_JoystickID *ids = SDL_GetGamepads(&n);
        for (int i = 0; i < n; i++) pad_open(ids[i]);
        SDL_free(ids);
    }
    extern void motion_event(const SDL_Event *e);  // runtime/hle/motion.c
    switch (e->type) {
    case SDL_EVENT_SENSOR_UPDATE: case SDL_EVENT_GAMEPAD_SENSOR_UPDATE:
        motion_event(e);
        break;
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP:
        if (e->type == SDL_EVENT_KEY_DOWN && e->key.scancode == SDL_SCANCODE_F9 && !e->key.repeat) g_debug_frame_request = 1;
        if (e->key.scancode < SDL_SCANCODE_COUNT) {
            uint8_t down = e->type == SDL_EVENT_KEY_DOWN;
            // SDL may deliver repeated key-down events while a key is held. The
            // binding state is unchanged in that case, so avoid rebuilding the
            // complete keyboard pad snapshot for every repeat.
            if (keys_down[e->key.scancode] != down) {
                keys_down[e->key.scancode] = down;
                recompute_keyboard();
            }
        }
        break;
    case SDL_EVENT_GAMEPAD_ADDED:
        pad_open(e->gdevice.which);
        break;
    case SDL_EVENT_JOYSTICK_ADDED:   // listed as a joystick but with no gamepad mapping: never a controller to the game
        if (!SDL_IsGamepad(e->jdevice.which))
            LOG("[input] joystick %u: %s (%04x:%04x) has no gamepad mapping - not used\n", (unsigned)e->jdevice.which,
                SDL_GetJoystickNameForID(e->jdevice.which), SDL_GetJoystickVendorForID(e->jdevice.which), SDL_GetJoystickProductForID(e->jdevice.which));
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        pad_close(e->gdevice.which);
        recompute_pad();
        break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP:
        recompute_pad();
        break;
    }
}

// Scripted input for testing: LARECOMP_INPUT="frame:BUTTON:frames,..." (BUTTON = A,B,X,Y,L,R,ZL,ZR,PLUS,
// MINUS,LEFT,UP,RIGHT,DOWN, or STICK_UP/DOWN/LEFT/RIGHT, RSTICK_UP/DOWN/LEFT/RIGHT, STICK_<degrees>: full tilt at
// that angle, 0 = right, 90 = up).
static _Atomic uint64_t script_buttons;
static _Atomic int32_t script_lx, script_ly, script_rx, script_ry;

// Tests of the bindings, through them like a real player:
// LARECOMP_HOST_INPUT="frame:key:<SDL key name>:frames,frame:pad:<button>:frames,..." holds a host key / controller
//   button (names as in larecomp.ini's bind_* lines: "Z", "Keypad 0", "south", "ltrigger"...);
//   "frame:lstick:<x>/<y>:frames" holds the controller's left stick there (raw SDL units, y up: a drifting stick).
// "frame:type:<text>" types <text> as real key events (down, text, up per character), through the overlay menu / name
//   entry first like a player's typing; "{Escape}" (any SDL key name) presses that key. No ',' or ':' in <text>.
// "frame:paste:<text>" sends <text> as one text event, the way SDL hands over a paste from the keyboard.
// "frame:sdlpad:<button>:frames" / "frame:sdlkey:<key>:frames" hold a controller button / key as real events (down
//   at frame, up `frames` later): they reach menus and the on-screen keyboard first, as a player's would.
// "frame:shot:<name>" saves the window (game + menus) to build/<name>.png.
// LARECOMP_BIND_TEST="frame:pad|key:<input>:<host>,..." starts a rebind capture of <input> (bind_* name: a, zl,
//   ls_up...) at that frame (the Controls tab shows it waiting) and presses <host> 90 frames later ("esc" cancels,
//   "wait" lets it time out); "frame:reset:pad|key" resets to the defaults.
static void push_key(SDL_Scancode sc, SDL_Keymod mod, bool down) {
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    e.key.which = TEST_DEVICE, e.key.scancode = sc, e.key.mod = mod, e.key.down = down;
    e.key.key = SDL_GetKeyFromScancode(sc, mod, false);
    SDL_PushEvent(&e);
}
char g_window_shot_request[256];  // a test's "shot": the renderer saves its next window image there, then clears it

static void test_push(uint64_t frame, unsigned long start, unsigned long len, const char *dev, const char *arg) {
    SDL_Event e;
    memset(&e, 0, sizeof e);
    if (!strcmp(dev, "shot")) {
        if (frame == start) snprintf(g_window_shot_request, sizeof g_window_shot_request, "build/%s.png", arg);
        return;
    }
    if (!strcmp(dev, "sdlkey")) {
        if (frame == start || frame == start + len) push_key(SDL_GetScancodeFromName(arg), SDL_KMOD_NONE, frame == start);
        return;
    }
    if (!strcmp(dev, "sdlpad")) {
        int b = bind_pad_from_name(arg);
        if (b < 0 || b >= SDL_GAMEPAD_BUTTON_COUNT || (frame != start && frame != start + len)) return;
        e.type = frame == start ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
        e.gbutton.which = TEST_DEVICE, e.gbutton.button = (Uint8)b, e.gbutton.down = frame == start;
        SDL_PushEvent(&e);
        return;
    }
    if (!strcmp(dev, "paste")) {  // (at the first frame from start where a menu text field has the keys: tap it any time)
        static unsigned long done[8];
        static int next;
        if (frame < start || !menu_text_field_active()) return;
        for (int i = 0; i < next && i < 8; i++)
            if (done[i] == start + 1) return;
        done[next % 8] = start + 1;
        static char pasted[8][400];  // (a text event keeps a pointer to its text: these live on)
        char *t = pasted[next++ % 8];
        snprintf(t, sizeof pasted[0], "%s", arg);
        LOG("[input] test: pasting %zu letters\n", strlen(t));
        e.type = SDL_EVENT_TEXT_INPUT, e.text.windowID = TEST_DEVICE, e.text.text = t;
        SDL_PushEvent(&e);
        return;
    }
    if (frame != start) return;
    LOG("[input] test: typing \"%s\"\n", arg);
    static char ascii[128][2];  // (a text event keeps a pointer to its text: these live on)
    for (const char *p = arg; *p; p++) {
        if (*p == '{' && strchr(p, '}')) {  // a named key
            char nm[32];
            size_t n = (size_t)(strchr(p, '}') - p - 1);
            snprintf(nm, sizeof nm, "%.*s", (int)(n < sizeof nm ? n : sizeof nm - 1), p + 1);
            SDL_Scancode sc = SDL_GetScancodeFromName(nm);
            push_key(sc, SDL_KMOD_NONE, true), push_key(sc, SDL_KMOD_NONE, false);
            p += n + 1;
            continue;
        }
        SDL_Keymod mod = SDL_KMOD_NONE;
        SDL_Scancode sc = SDL_GetScancodeFromKey((SDL_Keycode)tolower((unsigned char)*p), &mod);
        if (isupper((unsigned char)*p)) mod |= SDL_KMOD_LSHIFT;
        push_key(sc, mod, true);
        int c = *p & 0x7f;
        ascii[c][0] = (char)c;
        memset(&e, 0, sizeof e);
        e.type = SDL_EVENT_TEXT_INPUT, e.text.windowID = TEST_DEVICE, e.text.text = ascii[c];
        SDL_PushEvent(&e);
        push_key(sc, mod, false);
    }
}

static void host_test_frame(uint64_t frame) {
    static const char *hspec, *bspec;
    static int init;
    if (!init) { init = 1; hspec = getenv("LARECOMP_HOST_INPUT"); bspec = getenv("LARECOMP_BIND_TEST"); host_test = hspec; }
    char buf[2048];
    if (hspec) {
        uint8_t keys[SDL_SCANCODE_COUNT] = {0};
        uint32_t padm = 0;
        int32_t sx = 0, sy = 0;
        snprintf(buf, sizeof buf, "%s", hspec);
        char *save = NULL;
        for (char *tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
            unsigned long start = 0, len = 10;
            char dev[8] = "", name[400] = "";
            if (sscanf(tok, "%lu:%7[a-z]:%399[^:]:%lu", &start, dev, name, &len) < 3) continue;
            if (!strcmp(dev, "type") || !strcmp(dev, "paste") || !strcmp(dev, "sdlpad") || !strcmp(dev, "sdlkey") || !strcmp(dev, "shot")) {
                test_push(frame, start, len, dev, name);
                continue;
            }
            if (frame < start || frame >= start + len) continue;
            if (!strcmp(dev, "key")) { SDL_Scancode sc = SDL_GetScancodeFromName(name); if (sc) keys[sc] = 1; }
            else if (!strcmp(dev, "lstick")) sscanf(name, "%d/%d", &sx, &sy);
            else { int h = bind_pad_from_name(name); if (h >= 0) padm |= 1u << h; }
        }
        bool kch = memcmp(keys, test_keys, sizeof keys) != 0, pch = padm != test_pad || sx != test_lx || sy != test_ly;
        memcpy(test_keys, keys, sizeof keys);
        test_pad = padm;
        test_lx = sx, test_ly = sy;
        if (kch) recompute_keyboard();
        if (pch) recompute_pad();
    }
    if (bspec) {
        snprintf(buf, sizeof buf, "%s", bspec);
        char *save = NULL;
        for (char *tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
            unsigned long start = 0;
            char dev[8] = "", in[16] = "", host[40] = "";
            if (sscanf(tok, "%lu:%7[a-z]:%15[a-z_]:%39[^:]", &start, dev, in, host) < 3) continue;
            if (!strcmp(dev, "reset")) { if (frame == start) bind_reset(!strcmp(in, "key") ? BIND_DEV_KEY : BIND_DEV_PAD); continue; }
            int d = !strcmp(dev, "key") ? BIND_DEV_KEY : BIND_DEV_PAD;
            if (frame == start) {
                LOG("[input] test: capture %s %s\n", dev, in);
                bind_capture_begin(d, bind_slot_from_name(in));
            }
            if (frame == start + 90 && strcmp(host, "wait")) {
                SDL_Event e;
                memset(&e, 0, sizeof e);
                if (!strcmp(host, "esc") || d == BIND_DEV_KEY) {
                    e.type = SDL_EVENT_KEY_DOWN;
                    e.key.scancode = !strcmp(host, "esc") ? SDL_SCANCODE_ESCAPE : SDL_GetScancodeFromName(host);
                } else {
                    int h = bind_pad_from_name(host);
                    if (h >= PADB_LTRIGGER) {
                        e.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
                        e.gaxis.axis = h == PADB_LTRIGGER ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
                        e.gaxis.value = 32767;
                    } else {
                        e.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
                        e.gbutton.button = (Uint8)h;
                    }
                }
                bind_capture_event(&e);
            }
        }
    }
}

static uint64_t g_pad_obj;
volatile int g_inject_plus;  // frames to hold Plus for the game (movie.c: A/B skip a skippable movie)
RT_ON_RESET(input_reboot_reset) { g_pad_obj = 0; g_inject_plus = 0; }  // (reboot: the controller object was guest memory)
void input_frame(uint64_t frame) {
    // Runtime configuration is supplied before the game starts and is not mutated afterwards.
    // Resolve these diagnostic/test switches once instead of searching the process environment every frame.
    static bool env_checked;
    static const char *dump_pad, *input_spec;
    if (!env_checked) {
        dump_pad = getenv("LARECOMP_DUMP_PAD");
        input_spec = getenv("LARECOMP_INPUT");
        env_checked = true;
    }
    if (g_pad_obj && dump_pad && frame % 600 == 0) {
        const uint8_t *m = (const uint8_t *)(uintptr_t)(g_pad_obj - 0x98);
        LOG("[pad] mgr %llx 4e0=%u 4e4=%u 4e8=%u 548=%#x 54c..=%02x %02x %02x 56c=%02x\n", g_pad_obj - 0x98,
            *(uint32_t *)(m + 0x4e0), *(uint32_t *)(m + 0x4e4), *(uint32_t *)(m + 0x4e8), *(uint32_t *)(m + 0x548),
            m[0x54c], m[0x54d], m[0x54e], m[0x56c]);
        for (int i = 0; i < 9; i++) {
            const uint8_t *o = m + 0x98 + 0x48 * i;
            uint64_t player = *(uint64_t *)(m + 0x10 * i);
            LOG("[pad]  ctl%d id %#x style %#x btn %#x conn %d %d | player %llx [8]=%u\n", i, *(uint32_t *)(o + 8),
                *(uint32_t *)(o + 0xc), *(uint32_t *)(o + 0x14), o[0x44], o[0x45], player,
                player ? *(uint32_t *)(uintptr_t)(player + 8) : 0);
        }
    }
    extern void watch_arm(void);
    watch_arm();
    host_test_frame(frame);
    extern bool g_benchmark;
    extern void benchmark_input(uint64_t *b, int32_t *lx, int32_t *ly, int32_t *rx, int32_t *ry);
    if (g_benchmark) {  // (its button on the title screen and its stick: hle/benchmark.c)
        uint64_t b;
        int32_t lx, ly, rx, ry;
        benchmark_input(&b, &lx, &ly, &rx, &ry);
        script_buttons = b, script_lx = lx, script_ly = ly, script_rx = rx, script_ry = ry;
        return;
    }
    const char *spec = input_spec;
    if (!spec) return;
    static const char *const names[] = {"A", "B", "X", "Y", "LSTICK", "RSTICK", "L", "R", "ZL", "ZR", "PLUS",
                                        "MINUS", "LEFT", "UP", "RIGHT", "DOWN"};
    uint64_t b = 0;
    int32_t lx = 0, ly = 0, rx = 0, ry = 0;
    static char buf[16384];  // (long scripted sessions: the perf walk is ~4 KB)
    snprintf(buf, sizeof buf, "%s", spec);
    for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
        unsigned long start = 0, len = 10;
        char name[32] = "";
        if (sscanf(tok, "%lu:%31[A-Z_0-9]:%lu", &start, name, &len) < 2) continue;
        if (frame < start || frame >= start + len) continue;
        if (!strcmp(name, "STICK_UP")) ly = 32767;
        else if (!strcmp(name, "STICK_DOWN")) ly = -32767;
        else if (!strcmp(name, "STICK_LEFT")) lx = -32767;
        else if (!strcmp(name, "STICK_RIGHT")) lx = 32767;
        else if (!strcmp(name, "RSTICK_UP")) ry = 32767;
        else if (!strcmp(name, "RSTICK_DOWN")) ry = -32767;
        else if (!strcmp(name, "RSTICK_LEFT")) rx = -32767;
        else if (!strcmp(name, "RSTICK_RIGHT")) rx = 32767;
        else if (!strncmp(name, "STICK_", 6) && name[6] >= '0' && name[6] <= '9') {
            double r = atoi(name + 6) * 3.14159265358979 / 180;
            lx = (int32_t)lround(cos(r) * 32767), ly = (int32_t)lround(sin(r) * 32767);
        }
        for (int i = 0; i < 16; i++) if (!strcmp(name, names[i])) b |= 1ull << i;
    }
    script_buttons = b;
    script_lx = lx;
    script_ly = ly;
    script_rx = rx;
    script_ry = ry;
}

extern bool coop_session_hold(void);    // coop_session.c
extern bool menu_input_captured(void);  // runtime/ui/menu.mm: overlay menu or name entry up (it has the keys / pad)

// Buttons held right now (keyboard, gamepad, test script), independent of whether the game polls (movies).
#ifdef __ANDROID__
extern _Atomic uint64_t g_touch_buttons;  // runtime/ui/touch_controls.mm: the on-screen controls
extern _Atomic int32_t g_touch_lx, g_touch_ly, g_touch_rx, g_touch_ry;
#define TOUCH_BUTTONS g_touch_buttons
#define TOUCH_LX g_touch_lx
#define TOUCH_LY g_touch_ly
#define TOUCH_RX g_touch_rx
#define TOUCH_RY g_touch_ry
#else
#define TOUCH_BUTTONS 0
#define TOUCH_LX 0
#define TOUCH_LY 0
#define TOUCH_RX 0
#define TOUCH_RY 0
#endif
uint64_t input_buttons_now(void) { return (menu_input_captured() ? 0 : key_buttons | pad_buttons | TOUCH_BUTTONS) | script_buttons; }

static int32_t clamp_axis(int32_t v) { return v > 32767 ? 32767 : v < -32767 ? -32767 : v; }

// NpadFullKeyState / NpadHandheldState / NpadJoy*State share this layout (0x28 bytes):
// {int64 sampling, u64 buttons, AnalogStick L {x,y}, AnalogStick R {x,y}, u32 attributes}
static void fill_state(Cpu *c) {
    uint8_t *s = (uint8_t *)(uintptr_t)c->x[0];
    uint32_t id = *(uint32_t *)(uintptr_t)c->x[1];
    memset(s, 0, 0x28);
    *(int64_t *)s = ++sampling;
    static int nlog;
    if (nlog < 6 && (sampling % 600) == 1) { nlog++; LOG("[input] GetNpadState id %#x lr %llx\n", id, c->x[30]); }
    if (id != 0) return;  // docked: only player 1 (FullKey); Handheld stays disconnected
    extern uint64_t g_watch_lo, g_watch_hi;
    if (id == 0 && !g_pad_obj) g_pad_obj = c->x[1] - 8;
    // These switches are process configuration, not per-poll state. Cache them on
    // the first player-1 sample so normal controller polling avoids getenv().
    static _Atomic int input_env_state;
    static const char *watch_pad_spec, *input_log_spec;
    if (id == 0) {
        int state = atomic_load_explicit(&input_env_state, memory_order_acquire);
        if (state != 2) {
            int expected = 0;
            if (atomic_compare_exchange_strong_explicit(&input_env_state, &expected, 1,
                                                        memory_order_acq_rel, memory_order_acquire)) {
                watch_pad_spec = getenv("LARECOMP_WATCH_PAD");
                input_log_spec = getenv("LARECOMP_INPUT");
                atomic_store_explicit(&input_env_state, 2, memory_order_release);
            } else {
                while (atomic_load_explicit(&input_env_state, memory_order_acquire) != 2)
                    __asm__ volatile("yield");
            }
        }
    }
    if (id == 0 && !g_watch_lo && watch_pad_spec) {
        unsigned lo = 0x98 + 0x10, hi = 0x98 + 0x48;  // offsets from the controller manager
        sscanf(watch_pad_spec, "%x,%x", &lo, &hi);
        g_watch_lo = c->x[1] - 8 - 0x98 + lo;
        g_watch_hi = c->x[1] - 8 - 0x98 + hi;
        LOG("[input] watching controller object %llx\n", c->x[1] - 8);
    }
    bool menu = menu_input_captured();  // the overlay menu / name entry has the controls (typing there isn't for the game)
    uint64_t b = menu ? script_buttons : key_buttons | pad_buttons | TOUCH_BUTTONS | script_buttons;
    {   // injected Plus: held for ~10 presented frames (the game polls several times per frame)
        extern uint64_t renderer_present_count(void);
        static uint64_t until;
        if (g_inject_plus > 0) { until = renderer_present_count() + 10; g_inject_plus = 0; }
        // Npad state is polled several times per frame. With no injected Plus
        // pending, avoid an otherwise unconditional renderer counter load on
        // every poll; clear the deadline once its short window has elapsed.
        if (until) {
            uint64_t frame = renderer_present_count();
            if (frame < until) b |= 1ull << BTN_PLUS;
            else until = 0;
        }
    }
    int32_t lx = clamp_axis((menu ? 0 : key_lx + pad_lx + TOUCH_LX) + script_lx), ly = clamp_axis((menu ? 0 : key_ly + pad_ly + TOUCH_LY) + script_ly);
    int32_t rx = clamp_axis((menu ? 0 : key_rx + pad_rx + TOUCH_RX) + script_rx), ry = clamp_axis((menu ? 0 : key_ry + pad_ry + TOUCH_RY) + script_ry);
    // stick directions also appear as buttons (bits 16-23)
    if (lx < -16000) b |= 1ull << 16;
    if (ly > 16000) b |= 1ull << 17;
    if (lx > 16000) b |= 1ull << 18;
    if (ly < -16000) b |= 1ull << 19;
    if (rx < -16000) b |= 1ull << 20;
    if (ry > 16000) b |= 1ull << 21;
    if (rx > 16000) b |= 1ull << 22;
    if (ry < -16000) b |= 1ull << 23;
    if (coop_session_hold()) b &= ~(1ull << BTN_A | 1ull << BTN_PLUS);  // (a co-op guest's title screen: the host isn't in its world)
    *(uint64_t *)(s + 8) = b;
    static uint64_t last_b;
    if (b != last_b && input_log_spec) LOG("[input] id %#x buttons %#llx (sampling %lld, lr %llx)\n", id, (unsigned long long)b, (long long)sampling, c->x[30]);
    last_b = b;
    *(int32_t *)(s + 16) = lx;
    *(int32_t *)(s + 20) = ly;
    *(int32_t *)(s + 24) = rx;
    *(int32_t *)(s + 28) = ry;
    *(uint32_t *)(s + 32) = 1;  // IsConnected
}

HLE_FUNC("_ZN2nn3hid12GetNpadStateEPNS0_16NpadFullKeyStateERKj", hid_state_fullkey) { fill_state(c); }
HLE_FUNC("_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyDualStateERKj", hid_state_dual) { fill_state(c); }
HLE_FUNC("_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyLeftStateERKj", hid_state_left) { fill_state(c); }
HLE_FUNC("_ZN2nn3hid12GetNpadStateEPNS0_17NpadHandheldStateERKj", hid_state_handheld) { fill_state(c); }
HLE_FUNC("_ZN2nn3hid12GetNpadStateEPNS0_17NpadJoyRightStateERKj", hid_state_right) { fill_state(c); }

// v1.6.0 (SDK 7.3.2) reads the newest `count` states instead: int GetNpadStates(State *out, int count, const NpadIdType &).
// The current state first, then copies with older sampling numbers (the game skips those it has seen by that number).
static void fill_states(Cpu *c) {
    uint8_t *out = (uint8_t *)(uintptr_t)c->x[0];
    int n = (int)(int32_t)c->x[1];
    if (n < 1) { c->x[0] = 0; return; }
    if (n > 16) n = 16;  // (the hid ring's depth)
    c->x[1] = c->x[2];   // (fill_state's arguments: state, id)
    fill_state(c);
    for (int i = 1; i < n; i++) {
        memcpy(out + i * 0x28, out, 0x28);
        *(int64_t *)(out + i * 0x28) -= i;
    }
    c->x[0] = (uint64_t)n;
}
HLE_FUNC("_ZN2nn3hid13GetNpadStatesEPNS0_16NpadFullKeyStateEiRKj", hid_states_fullkey) { fill_states(c); }
HLE_FUNC("_ZN2nn3hid13GetNpadStatesEPNS0_16NpadJoyDualStateEiRKj", hid_states_dual) { fill_states(c); }
HLE_FUNC("_ZN2nn3hid13GetNpadStatesEPNS0_16NpadJoyLeftStateEiRKj", hid_states_left) { fill_states(c); }
HLE_FUNC("_ZN2nn3hid13GetNpadStatesEPNS0_17NpadHandheldStateEiRKj", hid_states_handheld) { fill_states(c); }
HLE_FUNC("_ZN2nn3hid13GetNpadStatesEPNS0_17NpadJoyRightStateEiRKj", hid_states_right) { fill_states(c); }

// FullKey for player 1 only (we report docked mode, where Handheld is unavailable)
HLE_FUNC("_ZN2nn3hid15GetNpadStyleSetERKj", hid_style_set) {
    uint32_t id = *(uint32_t *)(uintptr_t)c->x[0];
    static int nlog;
    if (nlog++ < 4) LOG("[input] GetNpadStyleSet id %#x\n", id);
    c->x[0] = id == 0 ? 1 : 0;  // docked: no handheld controller
}

// BindNpadStyleSetUpdateEvent(id, SystemEventType*, clear mode): signaled once so the game sees a
// controller connected.
#include "../kernel.h"
HLE_FUNC("_ZN2nn3hid27BindNpadStyleSetUpdateEventERKjPNS_2os15SystemEventTypeENS3_14EventClearModeE", hid_bind_style_event) {
    uint32_t w, r;
    KEvent *ev = kernel_create_event_pair(&w, &r);
    pthread_mutex_lock(&g_klock);
    kernel_signal(ev);
    pthread_mutex_unlock(&g_klock);
    uint64_t clear_mode = c->x[2];
    c->x[0] = c->x[1];
    c->x[1] = r;
    c->x[2] = 0;
    c->x[3] = clear_mode;
    guest_call(c, guest_sym("_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE"));
    LOG("[input] style set update event bound\n");
}

// Vibration devices: accepted but inert (the SDK's vibration node graph stays recompiled).
HLE_FUNC("_ZN2nn3hid25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE", hid_init_vibration) { (void)c; }
HLE_FUNC("_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", hid_vibration_handles) {
    uint32_t *out = (uint32_t *)(uintptr_t)c->x[0];
    int n = (int)c->x[1] < 2 ? (int)c->x[1] : 2;
    uint32_t id = *(uint32_t *)(uintptr_t)c->x[2];
    for (int i = 0; i < n; i++) out[i] = (id & 0xFF) << 8 | (uint32_t)i | 0x03000000u;  // type, player, position
    c->x[0] = (uint64_t)n;
}
HLE_FUNC("_ZN2nn3hid22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE", hid_vibration_info) {
    uint32_t *info = (uint32_t *)(uintptr_t)c->x[0];
    uint32_t h = *(uint32_t *)(uintptr_t)c->x[1];
    info[0] = 1;        // VibrationDeviceType_LinearResonantActuator
    info[1] = h & 1;    // position: left / right
}
