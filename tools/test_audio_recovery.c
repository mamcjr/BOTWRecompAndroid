// Tests for the SDL audio stream auto-recovery state machine.
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../runtime/services/audio_recovery.h"

static void test_disabled_or_unwanted(void) {
    AudioRecoverySignals sig;
    audio_recovery_signals_reset(&sig);

    AudioRecovery ar;
    audio_recovery_state_init(&ar, &sig, false);
    audio_recovery_signal_device_removed(&sig);
    bool in_bg = false;
    uint32_t rgen = 0, dgen = 0;
    audio_recovery_load_signals(&sig, &in_bg, &rgen, &dgen);
    AudioRecoveryInput in = {
        .in_bg = in_bg,
        .has_stream = false,
        .stalled = true,
        .disabled = false,
        .resume_gen = rgen,
        .removed_gen = dgen,
        .now_ns = 1000000000ull,
    };
    AudioRecoveryDecision dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_NONE && !dec.kick_on_resume && !dec.reset_drain);

    audio_recovery_state_init(&ar, &sig, true);
    in.disabled = true;
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_NONE && !dec.kick_on_resume && !dec.reset_drain);
}

static void test_device_removed_and_retry_backoff(void) {
    AudioRecoverySignals sig;
    audio_recovery_signals_reset(&sig);
    AudioRecovery ar;
    audio_recovery_state_init(&ar, &sig, true);

    // Trigger disconnect at now_ns == 0 and confirm cooldown is NOT bypassed when last_reopen_ns == 0.
    audio_recovery_signal_device_removed(&sig);
    bool in_bg = false;
    uint32_t rgen = 0, dgen = 0;
    audio_recovery_load_signals(&sig, &in_bg, &rgen, &dgen);
    AudioRecoveryInput in = {
        .has_stream = true,
        .resume_gen = rgen,
        .removed_gen = dgen,
        .now_ns = 0,
    };
    AudioRecoveryDecision dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_REOPEN);
    assert(dec.reset_drain);
    assert(strcmp(dec.reason, "device removed") == 0);

    // Duplicate removal within 1s cooldown must be ignored.
    audio_recovery_signal_device_removed(&sig);
    audio_recovery_load_signals(&sig, &in_bg, &rgen, &dgen);
    in.removed_gen = dgen;
    in.now_ns = 500000000ull;
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_NONE);

    // Another removal after 1s cooldown fires immediately.
    audio_recovery_signal_device_removed(&sig);
    audio_recovery_load_signals(&sig, &in_bg, &rgen, &dgen);
    in.removed_gen = dgen;
    in.now_ns = 1000000000ull;
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_REOPEN);
    assert(strcmp(dec.reason, "device removed") == 0);

    // Simulated reopen failure: stream is NULL -> retries only after 2s backoff.
    ar.reopen_pending = true;
    in.has_stream = false;
    in.now_ns = 2500000000ull;
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_NONE);

    in.now_ns = 3000000000ull;
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_REOPEN);
    assert(dec.reset_drain);
    assert(strcmp(dec.reason, "retry") == 0);
}

static void test_foreground_stall_escalation(void) {
    AudioRecoverySignals sig;
    audio_recovery_signals_reset(&sig);
    AudioRecovery ar;
    audio_recovery_state_init(&ar, &sig, true);

    AudioRecoveryInput in = {
        .has_stream = true,
        .stalled = true,
        .now_ns = 1000000000ull,
    };
    AudioRecoveryDecision dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_NONE);

    // Below 350 ms -> still waiting.
    in.now_ns = 1300000000ull;
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_NONE);

    // At 350 ms -> single resume kick.
    in.now_ns = 1350000000ull;
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_RESUME_KICK);

    // Repeated call at 500 ms must not repeat the resume kick.
    in.now_ns = 1500000000ull;
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_NONE);

    // Recovery clears stall timer before 750 ms threshold.
    in.stalled = false;
    in.now_ns = 1600000000ull;
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_NONE);
    assert(ar.stall_since_ns == 0 && !ar.tried_resume_kick);

    // New stall reaches 750 ms -> full stream reopen.
    in.stalled = true;
    in.now_ns = 2000000000ull;
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_NONE);
    in.now_ns = 2350000000ull;
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_RESUME_KICK);
    in.now_ns = 2750000000ull;
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_REOPEN);
    assert(dec.reset_drain);
    assert(strcmp(dec.reason, "foreground stall") == 0);
}

static void test_background_and_resume_grace(void) {
    AudioRecoverySignals sig;
    audio_recovery_signals_reset(&sig);
    AudioRecovery ar;
    audio_recovery_state_init(&ar, &sig, true);

    // Enter background while stalled; stall timer clears cleanly cleanly via packed bg_resume signal.
    audio_recovery_signal_background(&sig, true);
    bool in_bg = false;
    uint32_t rgen = 0, dgen = 0;
    audio_recovery_load_signals(&sig, &in_bg, &rgen, &dgen);
    assert(in_bg);
    AudioRecoveryInput in = {
        .in_bg = in_bg,
        .has_stream = true,
        .stalled = true,
        .resume_gen = rgen,
        .removed_gen = dgen,
        .now_ns = 5000000000ull,
    };
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_NONE);

    // Return to foreground: emits immediate kick_on_resume and starts 400 ms grace window.
    audio_recovery_signal_background(&sig, false);
    audio_recovery_load_signals(&sig, &in.in_bg, &in.resume_gen, &in.removed_gen);
    assert(!in.in_bg && in.resume_gen == 1u);
    in.now_ns = 6000000000ull;
    AudioRecoveryDecision dec = audio_recovery_eval(&ar, &in);
    assert(dec.kick_on_resume);
    assert(dec.action == AUDIO_RECOVERY_NONE);

    // At 360 ms stalled, we are still inside the 400 ms resume grace window -> wait.
    in.now_ns = 6360000000ull;
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_NONE);

    // Once grace expires (>= 400 ms), resume kick fires.
    in.now_ns = 6400000000ull;
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_RESUME_KICK);

    // A device-removed event arriving during background must NOT be swallowed upon resume.
    audio_recovery_signal_background(&sig, true);
    audio_recovery_signal_device_removed(&sig);
    audio_recovery_load_signals(&sig, &in.in_bg, &in.resume_gen, &in.removed_gen);
    assert(in.in_bg);
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_NONE);
    audio_recovery_signal_background(&sig, false);
    audio_recovery_load_signals(&sig, &in.in_bg, &in.resume_gen, &in.removed_gen);
    in.now_ns = 8000000000ull;
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_REOPEN);
    assert(strcmp(dec.reason, "device removed") == 0);
}

static void test_env_kill_switches(void) {
    assert(!audio_recovery_env_disabled(NULL, NULL));
    assert(!audio_recovery_env_disabled("0", "1"));
    assert(!audio_recovery_env_disabled(NULL, "1"));
    assert(audio_recovery_env_disabled("1", NULL));
    assert(audio_recovery_env_disabled("1", "1"));
    assert(audio_recovery_env_disabled(NULL, "0"));
    assert(audio_recovery_env_disabled("0", "0"));
}

int main(void) {
    test_disabled_or_unwanted();
    test_device_removed_and_retry_backoff();
    test_foreground_stall_escalation();
    test_background_and_resume_grace();
    test_env_kill_switches();
    printf("test_audio_recovery: all tests passed!\n");
    return 0;
}
