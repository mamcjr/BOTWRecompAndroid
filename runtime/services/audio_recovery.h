// Pure C11 state machine for recovering stalled or disconnected SDL audio streams.
// Keeps foreground stall detection, resume grace periods, and reopen backoff free of SDL3
// dependencies so standalone host and Android unit tests can verify every transition.
#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __ANDROID__
void audio_on_background(bool on);
void audio_on_device_removed(void);
#endif

enum {
    AUDIO_RECOVERY_NONE = 0,
    AUDIO_RECOVERY_RESUME_KICK = 1,  // Resume the existing SDL stream once after foreground grace expires.
    AUDIO_RECOVERY_REOPEN = 2,       // Tear down and reopen the SDL stream after disconnect or prolonged stall.
};

#define AUDIO_RECOVERY_RESUME_GRACE_NS     400000000ull   // 400 ms post-resume grace before kicking/reopening a stalled device
#define AUDIO_RECOVERY_RESUME_KICK_NS      350000000ull   // 350 ms stalled -> single SDL_ResumeAudioStreamDevice attempt
#define AUDIO_RECOVERY_STALL_REOPEN_NS     750000000ull   // 750 ms stalled -> full stream reopen
#define AUDIO_RECOVERY_REMOVED_COOLDOWN_NS 1000000000ull  // 1 s minimum interval after SDL_EVENT_AUDIO_DEVICE_REMOVED
#define AUDIO_RECOVERY_RETRY_COOLDOWN_NS   2000000000ull  // 2 s backoff between retry/stall reopens

typedef struct {
    bool want_stream;
    bool tried_resume_kick;
    bool reopen_pending;
    bool have_reopen;
    uint32_t seen_resume_gen;
    uint32_t seen_removed_gen;
    uint64_t stall_since_ns;
    uint64_t last_reopen_ns;
    uint64_t resume_grace_until_ns;
} AudioRecovery;

typedef struct {
    bool in_bg;
    bool has_stream;
    bool stalled;
    bool sibling_reset;  // Set when a sibling stream closed this stream while cycling the physical audio device.
    bool disabled;
    uint32_t resume_gen;
    uint32_t removed_gen;
    uint64_t now_ns;
} AudioRecoveryInput;

typedef struct {
    int action;           // AUDIO_RECOVERY_NONE / RESUME_KICK / REOPEN
    bool kick_on_resume;  // Resume existing device immediately upon foreground transition (suppressed on REOPEN)
    bool reset_drain;     // Caller should clear Drain stalled/next/last state
    bool cycle_device;    // Tear down all sibling streams / zombie physical device before reopening
    const char *reason;   // Diagnostic label when action == AUDIO_RECOVERY_REOPEN
} AudioRecoveryDecision;

#define AUDIO_RECOVERY_BG_BIT    (1ull << 63)
#define AUDIO_RECOVERY_RGEN_MASK 0xFFFFFFFFull

typedef struct {
    // Pack in_bg (bit 63) and resume_gen (low 32 bits) together so worker threads never read a torn pair.
    _Atomic uint64_t bg_resume;
    _Atomic uint32_t removed_gen;
} AudioRecoverySignals;

static inline bool audio_recovery_env_disabled(const char *no_audio, const char *recovery) {
    if (no_audio && strcmp(no_audio, "0") != 0) return true;
    return recovery && strcmp(recovery, "0") == 0;
}

static inline void audio_recovery_signals_reset(AudioRecoverySignals *sig) {
    atomic_store_explicit(&sig->bg_resume, 0, memory_order_release);
    atomic_store_explicit(&sig->removed_gen, 0, memory_order_release);
}

static inline void audio_recovery_signal_background(AudioRecoverySignals *sig, bool on) {
    uint64_t cur = atomic_load_explicit(&sig->bg_resume, memory_order_relaxed);
    uint64_t next;
    do {
        uint64_t rgen = cur & AUDIO_RECOVERY_RGEN_MASK;
        if (!on) rgen = (rgen + 1ull) & AUDIO_RECOVERY_RGEN_MASK;
        next = (on ? AUDIO_RECOVERY_BG_BIT : 0ull) | rgen;
    } while (!atomic_compare_exchange_weak_explicit(&sig->bg_resume, &cur, next, memory_order_release,
                                                   memory_order_relaxed));
}

static inline void audio_recovery_signal_device_removed(AudioRecoverySignals *sig) {
    atomic_fetch_add_explicit(&sig->removed_gen, 1, memory_order_release);
}

static inline void audio_recovery_load_signals(const AudioRecoverySignals *sig, bool *out_in_bg,
                                               uint32_t *out_resume_gen, uint32_t *out_removed_gen) {
    uint64_t packed = atomic_load_explicit(&sig->bg_resume, memory_order_acquire);
    if (out_in_bg) *out_in_bg = (packed & AUDIO_RECOVERY_BG_BIT) != 0;
    if (out_resume_gen) *out_resume_gen = (uint32_t)(packed & AUDIO_RECOVERY_RGEN_MASK);
    if (out_removed_gen) *out_removed_gen = atomic_load_explicit(&sig->removed_gen, memory_order_acquire);
}

static inline void audio_recovery_state_init(AudioRecovery *ar, const AudioRecoverySignals *sig, bool want_stream) {
    memset(ar, 0, sizeof *ar);
    ar->want_stream = want_stream;
    if (sig) {
        uint64_t packed = atomic_load_explicit(&sig->bg_resume, memory_order_acquire);
        ar->seen_resume_gen = (uint32_t)(packed & AUDIO_RECOVERY_RGEN_MASK);
        ar->seen_removed_gen = atomic_load_explicit(&sig->removed_gen, memory_order_acquire);
    }
}

static inline bool audio_recovery_cooldown_ready(const AudioRecovery *ar, uint64_t now_ns, uint64_t cooldown_ns) {
    if (!ar->have_reopen) return true;
    return now_ns >= ar->last_reopen_ns && (now_ns - ar->last_reopen_ns) >= cooldown_ns;
}

static inline AudioRecoveryDecision audio_recovery_eval(AudioRecovery *ar, const AudioRecoveryInput *in) {
    AudioRecoveryDecision out = {AUDIO_RECOVERY_NONE, false, false, false, NULL};
    if (!ar->want_stream || in->disabled) return out;

    if (in->in_bg) {
        ar->stall_since_ns = 0;
        ar->tried_resume_kick = false;
        ar->seen_resume_gen = in->resume_gen;
        // Keep seen_removed_gen unacknowledged while paused so a disconnect during background triggers reopen on resume.
        return out;
    }

    if (in->resume_gen != ar->seen_resume_gen) {
        ar->seen_resume_gen = in->resume_gen;
        // Clear any pre-pause stall timer so a brief bg/fg bounce missed by the worker thread respects resume grace.
        ar->stall_since_ns = 0;
        ar->tried_resume_kick = false;
        ar->resume_grace_until_ns = (UINT64_MAX - in->now_ns < AUDIO_RECOVERY_RESUME_GRACE_NS)
                                        ? UINT64_MAX
                                        : (in->now_ns + AUDIO_RECOVERY_RESUME_GRACE_NS);
        if (in->has_stream) out.kick_on_resume = true;
    }

    if (in->removed_gen != ar->seen_removed_gen) {
        // Defer acknowledging removed_gen until cooldown expires so rapid route churn is coalesced, not lost.
        if (audio_recovery_cooldown_ready(ar, in->now_ns, AUDIO_RECOVERY_REMOVED_COOLDOWN_NS)) {
            ar->seen_removed_gen = in->removed_gen;
            ar->have_reopen = true;
            ar->last_reopen_ns = in->now_ns;
            out.action = AUDIO_RECOVERY_REOPEN;
            out.kick_on_resume = false;
            out.reset_drain = true;
            out.cycle_device = true;
            out.reason = "device removed";
            ar->stall_since_ns = 0;
            ar->tried_resume_kick = false;
            return out;
        }
    }

    if (!in->has_stream && in->sibling_reset) {
        ar->have_reopen = true;
        ar->last_reopen_ns = in->now_ns;
        out.action = AUDIO_RECOVERY_REOPEN;
        out.kick_on_resume = false;
        out.reset_drain = true;
        out.cycle_device = false;
        out.reason = "sibling reset";
        ar->stall_since_ns = 0;
        ar->tried_resume_kick = false;
        return out;
    }

    if (!in->has_stream && ar->reopen_pending &&
        audio_recovery_cooldown_ready(ar, in->now_ns, AUDIO_RECOVERY_RETRY_COOLDOWN_NS)) {
        ar->have_reopen = true;
        ar->last_reopen_ns = in->now_ns;
        out.action = AUDIO_RECOVERY_REOPEN;
        out.kick_on_resume = false;
        out.reset_drain = true;
        out.cycle_device = true;
        out.reason = "retry";
        return out;
    }

    if (in->has_stream && in->stalled) {
        if (!ar->stall_since_ns) ar->stall_since_ns = in->now_ns ? in->now_ns : 1;
        uint64_t stalled_ns = in->now_ns >= ar->stall_since_ns ? (in->now_ns - ar->stall_since_ns) : 0;
        if (in->now_ns >= ar->resume_grace_until_ns) {
            if (!ar->tried_resume_kick && stalled_ns >= AUDIO_RECOVERY_RESUME_KICK_NS) {
                ar->tried_resume_kick = true;
                out.action = AUDIO_RECOVERY_RESUME_KICK;
            } else if (stalled_ns >= AUDIO_RECOVERY_STALL_REOPEN_NS &&
                       audio_recovery_cooldown_ready(ar, in->now_ns, AUDIO_RECOVERY_RETRY_COOLDOWN_NS)) {
                ar->have_reopen = true;
                ar->last_reopen_ns = in->now_ns;
                out.action = AUDIO_RECOVERY_REOPEN;
                out.kick_on_resume = false;
                out.reset_drain = true;
                out.cycle_device = true;
                out.reason = "foreground stall";
                ar->stall_since_ns = 0;
                ar->tried_resume_kick = false;
            }
        }
    } else if (!in->stalled) {
        ar->stall_since_ns = 0;
        ar->tried_resume_kick = false;
    }

    return out;
}
