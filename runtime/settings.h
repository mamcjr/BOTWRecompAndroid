// User settings (botwrecompandroid.ini next to the executable's working directory), edited from the in-game menu.
#pragma once
// the performance overlay's items (Settings.overlay_items, ui/perf_overlay.mm). OVERLAY_LOW1 (the 1% low) is off by
// default: outside OVERLAY_ALL, so a saved overlay_items = 63 keeps it off too
enum { OVERLAY_FPS = 1, OVERLAY_THROTTLE = 2, OVERLAY_GPU = 4, OVERLAY_CPU = 8, OVERLAY_BATTERY = 16, OVERLAY_MEMORY = 32,
       OVERLAY_ALL = 63, OVERLAY_LOW1 = 64, OVERLAY_POWER = 128 /* the battery's watts: off by default too */ };
#include <stdbool.h>

// Settings.out_lines: the choices besides Auto and the screen's own
static inline bool out_lines_ok(int n) {
    return n == 1440 || n == 1080 || n == 900 || n == 810 || n == 720 || n == 630 || n == 540;
}

enum { ASPECT_UNLOCKED = 0, ASPECT_ORIGINAL = 1 };
enum { RES_MATCH = 0, /* 1..8 = 1x..8x */ RES_DYNAMIC = 9, RES_Q75 = 10, RES_Q25 = 11, RES_Q50 = 12,
       RES_Q65 = 13, RES_Q68 = 14, RES_Q70 = 15, RES_Q85 = 16 };
// (11 was 67% of the display: larecomp.ini "67%" now loads as RES_Q75)
enum { OUT_AUTO = -1 };  // (Settings.out_lines)
enum { UPSCALE_BILINEAR = 0, UPSCALE_METALFX = 1 /* macOS */, UPSCALE_FSR1 = 2 /* AMD FSR 1 */,
       UPSCALE_SGSR1 = 3 /* Vulkan: Snapdragon Game Super Resolution 1 */, UPSCALE_BICUBIC = 4,
       UPSCALE_BICUBIC_SHARP = 5 /* bicubic, then FSR 1's sharpening */,
       UPSCALE_S2NSR = 6 /* Android: Swap2 Neural Super Resolution, on a Snapdragon's NPU */ };
#ifdef __APPLE__
#define UPSCALE_SHARP UPSCALE_METALFX  // each OS's non-bilinear upscaler (the default)
#else
#define UPSCALE_SHARP UPSCALE_FSR1
#endif
// Settings.scale_filter: how the GPU resizes the final image to the window (nvn/vulkan/exec.c vk_present_draw). The
// values are stable (the ini keeps their names: settings.c); bilinear, 0, is what the present always did.
enum { SCALE_FILTER_BILINEAR = 0, SCALE_FILTER_NEAREST = 1, SCALE_FILTER_BICUBIC = 2, SCALE_FILTER_FSR1 = 3 };
enum { FG_LSFG = 0, FG_S2NFG = 1 };  // Settings.fg_engine: who makes the frames (vulkan/lsfg; vulkan/s2nfg.c)
enum { AA_OFF = 0, AA_SMAA = 1, AA_FXAA = 2 };
enum { HDR_OFF = 0, HDR_AUTO = 1, HDR_PQ10 = 2, HDR_SCRGB = 3 };
enum { ANISO_DEFAULT = 0, ANISO_4X = 4, ANISO_8X = 8, ANISO_16X = 16 };
enum { AUDIO_CH_STEREO = 0, AUDIO_CH_51 = 1 };
// System language served to the game (runtime/services/am.c GetDesiredLanguage, services/hid_set.c GetLanguageCode):
// the game picks its text language from it, as it would from the Switch's own system setting. LANG_AUTO follows the
// host locale ($LC_ALL / $LC_MESSAGES / $LANG); the rest are the codes of the languages the game has text for.
enum { LANG_AUTO = 0, N_LANGUAGES = 15 };
extern const char *const g_language_codes[N_LANGUAGES];  // what the game is told: "ja", "en-US", "es", ...
extern const char *const g_language_names[N_LANGUAGES];  // for the menu ("Auto", "Japanese", ..., "Spanish")

enum { PAD_GYRO_AXES_REV = 2 };

typedef struct {
    int aspect;          // ASPECT_*: unlocked = fill the window (wider/taller views), original = 16:9 with bars
    bool center_world_map;  // use the original map proportions on narrow landscape screens in Unlocked mode
    bool fullscreen;
    int dyn_min;         // Internal resolution Dynamic: never below this share of the display, % (50..100; nvn/output_scale.c)
    int res_mode;        // RES_MATCH, 1..4 (N x the Switch's docked 900p scene), RES_DYNAMIC, RES_Q85/75/70/68/65/50/25 (share of the display)
    int upscaler;        // UPSCALE_*: how a lower internal resolution reaches the window (MetalFX: macOS, FSR 1: Windows)
    int out_lines;       // Output resolution: the final image (scene + HUD) at most this many lines, scaled up to the
                         // screen at the end (0: the screen's own; 1440 ... 540, settings.c out_lines_ok; OUT_AUTO: 1080 on taller
                         // screens, Android's default) - nvn/output_scale.c
    bool out_display;    // Android: Output resolution's image scaled up to the screen by the display (the window images
                         // at its size, the compositor scaling them) instead of the GPU's last pass - nvn/vulkan/device.c
    int scale_filter;    // SCALE_FILTER_*: Android: the GPU's resize of the final image to the window when it is smaller
                         // (not the 3D scene's upscale: upscaler)
    int antialias;       // AA_*: anti-aliasing of the game image before it is scaled to the window
    float color_saturation, color_contrast, color_brightness;  // Video > Color: a last post pass (1 / 1 / 1: off)
    int hdr_mode;        // HDR_*: swapchain and post-tonemap display mode (Off / Auto / HDR10 PQ / scRGB)
    int hdr_paper_white; // 80..300 nits reference white level for HUD and SDR diffuse
    bool hdr_paper_white_auto; // ambient-linked Auto Paper White (140..225 nits from display brightness)
    int hdr_peak_nits;   // 600..1600 nits target peak display luminance
    bool no_game_fxaa;   // bypass BOTW's blurry built-in FXAA pass cleanly (sharper SGSR1 + GPU savings)
    bool sgsr_edge_aa;   // AFBC-safe morphological silhouette edge AA before SGSR1 (when game FXAA skipped)
    int sgsr_sharpness;  // SGSR 1 edge sharpness x100 (50..300, default 115 -> 1.15)
    int aniso_override;  // ANISO_*: opt-in sampler anisotropic filtering floor (0/4/8/16)
    int shadow_scale;    // 1 or 2: BOTW sun shadow cascade resolution multiplier (opt-in 2x)
    int ssao_res;        // 0 Default, 1 1.5x, 2 1:1 (BOTW 800x450 / 400x225 AO & half-res lighting)
    bool lod_bias_ultra; // apply -0.585 mip LOD bias strictly to world 3D textures
    bool shadows;        // the game's shadows drawn (off: their draws skipped - a flatter picture, a little less GPU
                         // work; vulkan/exec.c)
    // Video > Effects: the game's post effects, each drawn or left out (vulkan/exec.c, by fragment-shader hash: BOTW
    // 1.9.0's / 1.8.2's programs, SavageWind's): the bloom's glow, the distance blur, the ambient occlusion, the light
    // lamps / torches / fires cast around them, the light shafts. Off: less GPU work - for GPU-bound phones (Mali)
    bool bloom, depth_of_field, ambient_occlusion, local_lights, light_shafts;
    bool grass;          // the field's grass drawn (off: its draws skipped, vulkan/exec.c)
    float volume;        // master volume, 1 = 100%
    int music_volume;    // percent of the game's music group volume at boot
    int effects_volume;  // percent of the game's effects group volume at boot
    int audio_channels;  // AUDIO_CH_*: stereo (2ch SDL3) or discrete 5.1 surround (6ch AAudio with stereo fallback)
    bool reverb;         // room reverb effect
    bool movie_audio;
    bool show_fps;
    bool motion;          // the phone's (or a controller's) gyroscope as the controller's motion sensor (hle/motion.c)
    int motion_source;    // whose: 0 automatic (a controller's once its gyroscope is alive), 1 the phone's, 2 a controller's
    int pad_gyro_axes;    // a controller's gyroscope axis order: 0 as reported, 1 y,x,z, 2 z,y,x, 3 x,z,y (hle/motion.c, #511)
    int pad_gyro_axes_rev; // 2: post-Nintendo-Android normalization (untagged non-zero swaps from 0.4.12 migrate to 0)
    bool lsfg; int lsfg_mult, lsfg_flow;  // frame generation (vulkan/lsfg): on, frames per game frame 2..4, motion resolution % (0: the game's)
    int fg_engine;        // FG_*: lsfg turns either on; S2NFG always shows 2 frames for one of the game's
    bool motion_flat;     // the phone's sensors as the Switch's screen in handheld mode, not a flat controller (hle/motion.c)
#ifdef __ANDROID__
    bool touch_controls;  // on-screen controls while no controller is connected (ui/touch_controls.mm)
    int overlay_style;    // Show FPS's overlay (ui/perf_overlay.mm): 0 full, 1 compact (one line), 2 the frame rate alone
    int overlay_scale, overlay_opacity;  // its size and opacity, % (40..150, 20..100)
    int overlay_bg;       // its background's opacity, % (0..100: 0 the text alone, outlined), under overlay_opacity
    bool overlay_fps_color;  // the frame rate green / yellow / red against the frame rate aimed at (hle/framepace.c)
    int overlay_items;    // OVERLAY_* bits: what it shows (all by default)
    float overlay_pos[2]; // its top left, a share of the screen, dragged there with a finger (negative: the corner)
    bool event_fps_unlock;  // in-game cutscenes and talks at the chosen frame rate, not 30 (hle/framepace.c)
    int fps_mode;         // 0: the game's own choice (30 / 60, the frame pacer), 1: 30 fps, 2: 60 fps, 3: 20 fps, 4: 45 fps,
                          // 5: 120 fps (what runs: fps_mode_now - 30 while the phone overheats, thermal_cap; 60 where
                          // 120 can't run: hle/framepace.c framepace_120_ok)
    int gpu_floor;        // Android, Turnip on an Adreno: the GPU clock floor held through KGSL (vulkan/gpu_floor.c): 0 off, 1 on, 2 auto (only while frames miss their deadline)
    bool thermal_cap;     // Android: 60 (or 40 / 45, 120) fps drop to 30 while Android says the phone is too hot (hle/framepace.c)
    bool shader_int32;    // shader address math in 32-bit words even where the driver offers 64-bit (vulkan/exec.c)
    bool native_code;     // Android: the game's own code on the CPU, no build of it (runtime/native.c); off by default
    bool pipe_prewarm;    // Android: recorded graphics pipelines built while a save loads (vulkan/exec.c; experimental, off by default)
    bool core_turns;      // Android: the threads of each core take turns, not only core 0's (kernel.c core0_init: mask 7,
                          // as LARECOMP_CORE_LOCKS=7, which overrides it; #401; experimental, off by default)
    bool files_in_place;  // Android: a setup reads the picked romfs/ where it is, no copy (services/fs.c); off by default
    bool sync_lag;        // Android: the game's next frame overlaps the GPU's last (nvn/objects.c nvnSyncWait); on by default
    bool late_input_latch;// Android: in 40 FPS @ 120 Hz mode, adaptively delay next-frame input poll to shave latency
    int low_ram;          // RAM saving (vulkan/exec.c vk_low_ram): -1 automatic (devices up to 4 GB), 1 on, 0 off; read once,
                          // as the app starts
    // Driver compatibility (the start screen's Settings > Prelaunch, ui/launcher.mm; from LASRecompAndroid), for GPUs
    // where a Turnip path draws wrong: read when the game starts (gpu_heap, inplace_reads) or when the app starts
    // (turnip_lrz, log_file). -1 Automatic: on for the Adreno 8xx GPUs these paths were made on, off elsewhere
    // (vulkan/device.c vk_adreno_8xx); 1 on, 0 off.
    int gpu_heap;         // Turnip: the game's memory mapped as GPU memory (vulkan/exec.c vk_heap_place); off: CPU copies
                          // (its Automatic: on for any Turnip that can place it - vulkan/device.c vk_turnip_heap_on)
    int inplace_reads;    // Turnip (Automatic on 8xx) and Mali (Automatic on, #549): draws sample targets they write as they are (vulkan/exec.c resolve_feedback); off: copies
    int turnip_lrz;       // Turnip's low-resolution Z; off: TU_DEBUG=nolrz before the driver loads (vulkan/device.c)
    int present_fifo;     // the swapchain's present mode: 1 FIFO (each image waits for the screen), 0 MAILBOX; -1
                          // Automatic: FIFO on Adreno 7xx (#367: the picture froze with MAILBOX while the game ran on),
                          // MAILBOX elsewhere (vulkan/device.c present_mode; LARECOMP_VK_PRESENT over it)
    int depth16;          // the game's 16-bit depth (NVN D16: its shadow maps) as: 0 D16, 1 D32, 2 D24; -1 Automatic (D32 on
                          // Huawei Maleoon, whose driver rejected D16 views - #301 - else D16). Read when the game starts;
                          // LARECOMP_DEPTH16=d16/d32/d24 over it (vulkan/textures.c depth16)
    int dyn_render;       // Vulkan dynamic rendering: 1 on, 0 classic VkRenderPass, -1 Automatic (off on ARM Mali r49+,
                          // on elsewhere: vulkan/device.c); LARECOMP_NO_DYNAMIC_RENDERING over it; restart to apply
    bool log_file;        // the log in a file as well (platform/android.c), to send with a report
    char gpu_model[64];   // the GPU of the last start ("Adreno (TM) 830v1"): turnip_lrz's Automatic, before the driver
    bool heap_file;       // the game's memory as GPU memory through an exported file mapped at its address, where the driver
                          // can't place it (Mali, Xclipse; experimental): vulkan/exec.c vk_heap_place, at the game's start
    char driver_env[256]; // the driver's own switches, NAME=value separated by spaces (Turnip's FD_DEV_FEATURES, TU_DEBUG;
                          // #227): set when the app starts, before the driver loads (vulkan/device.c)
#define TOUCH_NCTL 19  // (ui/touch_controls.mm: LAS's 12, then the right stick, L3 / R3 and the d-pad)
    float touch_pos[TOUCH_NCTL][2];  // each on-screen control's place, a share of the screen (negative: default)
    // The icon layout (ui/touch_controls.mm), in the world only - the classic one above stays in the game's menus:
    // touch_scheme 1 (0: the classic one everywhere), its controls' places of their own
#define TOUCH_NCTL2 25
    int touch_scheme;
    float touch_pos2[TOUCH_NCTL2][2];
    float touch_size[TOUCH_NCTL], touch_size2[TOUCH_NCTL2];  // each control's own size (times touch_scale; 0: 1)
    float touch_aim_sens;  // the icon layout's bow / throw drag: how fast it turns the aim (1: the default)
    bool touch_minimap_top;  // the minimap group up at the top while the touch controls are up (#254: off keeps it in place)
    bool touch_talk;       // the icon layout gives way to a talk: only the stick, A and B (false: all its controls stay)
    // Asked for on Discord and in #721 (ui/touch_controls.mm hold_frame), all off by default: the shield / lock-on (ZL) and
    // the sprint (B) kept held by a tap until the next one; the left stick pushed well past its edge sprints, and let go
    // there, pushed up, Link keeps running; the d-pad always in the icon layout; no controls while a cutscene plays;
    // A in the attack's place while riding
    bool touch_lock_toggle, touch_run_toggle, touch_auto_run, touch_dpad, touch_hide_events, touch_ride;
    float touch_scale, touch_opacity;
    // FPS-style touch play (ui/touch_controls.mm): the camera by dragging a finger (its speed tilts the right stick)
    // instead of holding a stick, at touch_drag_sens; the sticks drawn only while a finger holds them; each stick's
    // area a whole half of the screen
    bool touch_drag_camera, touch_sticks_hidden, touch_half_areas;
    float touch_drag_sens;
    // The direct camera (hle/touch_cam.c): a drag turns the camera by its travel instead of tilting the stick, at
    // touch_cam_sens (1: half the screen's width is half a turn), the pitch at touch_cam_sens_y of that,
    // and touch_cam_aim of both while aiming (the bow, a throw, the scope)
    bool touch_cam_direct;
    float touch_cam_sens, touch_cam_sens_y, touch_cam_aim;
    float stick_deadzone;  // a controller's sticks: a round dead zone (share of the travel, 0-0.4), rescaled past it
                           // (hle/input.c): worn sticks that drift. 0: the game's own only
    float stick_anti_deadzone;  // 0-0.3: past the dead zone a stick reads at least this much (hle/input.c), for games that
                                // ignore small stick movements; 0: off
    int vibration;         // a controller's rumble from the game's vibration (hle/input.c), % (0: off; 100 by default)
    bool vibration_phone;  // the phone's own motor where no controller has one (hle/input.c; off by default)
#endif
    int language;        // LANG_AUTO or an index into g_language_codes: the game's text language
    bool aspect_asked;   // the start screen's one-time "authentic 16:9 or unlocked?" question was answered
    bool menu_tip_seen;  // the start screen's one-time "how to open the menu" note was shown (first PLAY ever)
    char mods_off[512];  // game mods turned off (runtime/mods.c: their folder names, separated by '|')
    // Co-op (runtime/ui/coop_menu.mm; game 1.9.0 only). coop_enabled: the co-op actor overlay is built at boot, so
    // rt_coop_wanted() (coop.c) must honour it; coop_tint: COOP_TINT_*; coop_port: the room's port when hosting;
    // coop_name: the nickname (UTF-8, COOP_NAME_LEN); coop_addr: the last address joined; coop_room: the name of the
    // room to create ("": "<nickname>'s room"). No password is stored.
    bool coop_enabled;
    bool coop_pc;  // PC compatibility mode: play with a PC running Savage Wind Co-op 0.6 (coop_net_set_pc_mode)
    bool coop_map_off;  // Options > Co-op "Players on the map" turned off (stored inverted: on by default; coop_map.inc)
    int coop_enemyhp;   // (ENEMYHP, coop_enemies.inc) host: shared enemies' life percent added per extra player (0 off, max 400)
    int coop_tint, coop_port;
    char coop_name[24];
    char coop_room[24];
    char coop_addr[128];
    char mods_order[1024];  // game mods' order, the top one first (runtime/mods.c: folder names, separated by '|'); it wins ties
    char mods_code[512];  // game mods whose own modules (exefs/subsdkN) are loaded (runtime/mods.c; the same way)
} Settings;

extern Settings g_settings;

// The frame rate mode in effect (hle/framepace.c): g_settings.fps_mode, or 1 (30 fps) while the thermal cap holds a
// 60, 40 / 45 or 120 fps mode down (and 2, 60 fps, for a 120 the screen or the game version can't run: framepace_120_ok).
// What the pacer, the swap interval and the resolution go by; the menus show the setting.
int fps_mode_now(void);
// The frame rate a fixed mode runs at (20, 30, 40 / 45, 60, 120; Auto: 60) - fps_mode_now()'s
int fps_mode_fps(void);
// 120 fps can run here: game version 1.8.2 or 1.9.0 (or none loaded yet: the start screen) and a screen that offers
// 110 Hz or more (Video > Frame rate offers it only then)
bool framepace_120_ok(void);
void framepace_thermal_sample(int thermal, float headroom);  // (once a second, from the activity: platform/android.c)
void settings_load(void);
void settings_save(void);
bool settings_migrate_pad_gyro_axes(int *out_prev);
void settings_set_pad_gyro_axes(int val);
// The menu's RESTORE DEFAULTS: the Video and Audio options back to the defaults (the language, the controls, the touch
// layout, mods and the one-time questions stay)
void settings_reset_defaults(void);
// The language code to serve the game ("es", "en-US", ...): the setting, or the host locale for LANG_AUTO
const char *settings_language(void);
// That code's name for the menu ("Spanish")
const char *settings_language_name(void);
// Android: the language of the menus' own text (ui/i18n.mm), from the phone's first preferred language: "pt", "es", "fr",
// "de", "it", "nl", "ru", "ja", "ko", "zh-Hans", "zh-Hant" (the game's languages), else "en". LARECOMP_HOST_LANG=<code>
// (tests). Elsewhere "en".
const char *settings_menu_language(void);
bool settings_host_portuguese(void);  // (settings_menu_language is "pt")
#ifdef __ANDROID__
#define LARECOMP_HAS_LATE_LATCH_SETTING 1
bool settings_eff_late_input_latch(void);
#endif
int settings_eff_hdr_mode(void);
float settings_eff_hdr_paper_white(void);
bool settings_eff_hdr_paper_white_auto(void);
float settings_eff_hdr_peak_nits(void);
bool settings_eff_no_game_fxaa(void);
bool settings_eff_sgsr_edge_aa(void);
float settings_eff_sgsr_sharpness(void);
int settings_eff_aniso_override(void);
int settings_eff_shadow_scale(void);
float settings_eff_ssao_scale(void);
bool settings_eff_lod_bias_ultra(void);
#ifdef __ANDROID__
#endif
bool settings_eff_audio_51(void);
