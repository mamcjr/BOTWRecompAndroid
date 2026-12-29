// The benchmark the player starts (Settings > Video > Benchmark; runtime/hle/benchmark.c, drawn by ui/benchmark_ui.mm):
// a fixed script in a few places of Hyrule, with the player's own settings as they are and a save made for it on the
// phone (runtime/bench_save.h). The player's save isn't opened. Android, game version 1.9.0.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BENCH_PLACES 6  // (more than the script has)

typedef struct {
    char name[32], title[48];
    bool ok;
    char why[120];              // not ok: what went wrong
    double seconds;             // measured
    int frames;
    double fps, fps_min, fps_max;  // the game's frames; min / max: the slowest and the fastest second
    double low1, low01;         // the mean of the slowest 1% / 0.1% of the frames, as a frame rate
    double p50, p95, p99;       // ms from one frame to the next
    double gpu, cpu;            // ms of work a frame, the median; -1: not known
    int stutters, compiles;     // frames over twice the place's median; shaders prepared while measuring
    double shown;               // images a second on the screen with frame generation; 0: it wasn't generating
    int limit;                  // the Frame rate setting's limit then (0: none, or lowered by the heat)
    float soc_start, soc_max, batt_start, batt_max, watts;  // -1: not known (watts: only off the charger)
    int thermal_max;            // Android's thermal status, 0-6; -1: not known
} BenchPlace;

enum { BENCH_NONE, BENCH_DONE, BENCH_STOPPED, BENCH_FAILED };
typedef struct {
    int id;                     // the run's number since the app started (0: none yet)
    int status;                 // BENCH_*
    char why[160];              // BENCH_FAILED: what went wrong
    int n, ok, of;              // the places tried, measured, in the script
    BenchPlace place[BENCH_PLACES], all;  // all: every measured frame together
    double took_s;
    float batt_start, batt_end;  // %, -1: not known
    bool plugged;
} BenchReport;

typedef struct { int at, of; const char *title, *step; int left_s; } BenchProgress;  // left_s: -1 not counted down

const char *benchmark_unavailable(void);  // why it can't run now (English, for tr()); NULL: it can
void benchmark_start(void);               // the next boot is the run's first (in the game: the caller asks for the reboot)
bool benchmark_pending(void);             // asked for, not booted yet (the start screen plays)
bool benchmark_running(void);             // its game is up: the player's controls and the menu are off
void benchmark_stop(void);                // ends it, back to the start screen
bool benchmark_over(void);                // (main.c, the game torn down) true once when a run just ended
void benchmark_progress(BenchProgress *out);
void benchmark_image_shown(void);         // each image on the screen, generated ones too
const BenchReport *benchmark_report(void);  // the last run's (BENCH_NONE: none yet)
const char *benchmark_save_dir(void);     // the folder the game's saves come from while a run is on, else NULL

#ifdef __cplusplus
}
#endif
