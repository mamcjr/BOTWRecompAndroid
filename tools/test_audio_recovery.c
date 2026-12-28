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
    in.removed_gen = dgen + 1;
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_NONE && !dec.kick_on_resume);
}

static void test_device_removed_deferred_cooldown_and_retry(void) {
    AudioRecoverySignals sig;
    audio_recovery_signals_reset(&sig);
    AudioRecovery ar;
    audio_recovery_state_init(&ar, &sig, true);

    // First disconnect reopens immediately and requests full physical device cycling.
    audio_recovery_signal_device_removed(&sig);
    AudioRecoveryInput in = {
        .has_stream = true,
        .now_ns = 1000000000ull,
    };
    audio_recovery_load_signals(&sig, &in.in_bg, &in.resume_gen, &in.removed_gen);
    AudioRecoveryDecision dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_REOPEN);
    assert(dec.cycle_device && dec.reset_drain && !dec.kick_on_resume);
    assert(strcmp(dec.reason, "device removed") == 0);
    assert(ar.stall_since_ns == 0 && !ar.tried_resume_kick);

    // Second disconnect within 1 s cooldown is NOT dropped; it waits until cooldown expires.
    audio_recovery_signal_device_removed(&sig);
    audio_recovery_load_signals(&sig, &in.in_bg, &in.resume_gen, &in.removed_gen);
    in.now_ns = 1500000000ull;
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_NONE);

    // Non-monotonic timestamp below last_reopen_ns must not wrap around and bypass cooldown.
    in.now_ns = 500000000ull;
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_NONE);

    // At 1.0 s after last reopen, the deferred disconnect fires once.
    in.now_ns = 2000000000ull;
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_REOPEN);
    assert(dec.cycle_device && strcmp(dec.reason, "device removed") == 0);

    // Simulate failed reopen: stream is NULL and reopen_pending is set -> retries after 2 s backoff.
    ar.reopen_pending = true;
    in.has_stream = false;
    in.now_ns = 3500000000ull;
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_NONE);

    in.now_ns = 4000000000ull;
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_REOPEN);
    assert(dec.cycle_device && dec.reset_drain && strcmp(dec.reason, "retry") == 0);
}

static void test_sibling_reset_immediate_reopen(void) {
    AudioRecoverySignals sig;
    audio_recovery_signals_reset(&sig);
    AudioRecovery ar;
    audio_recovery_state_init(&ar, &sig, true);
    ar.have_reopen = true;
    ar.last_reopen_ns = 1000000000ull;

    // Sibling reset reopens immediately without waiting 2 s and without cycling siblings again.
    AudioRecoveryInput in = {
        .has_stream = false,
        .sibling_reset = true,
        .now_ns = 1050000000ull,
    };
    AudioRecoveryDecision dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_REOPEN);
    assert(!dec.cycle_device && dec.reset_drain && strcmp(dec.reason, "sibling reset") == 0);
}

static void test_foreground_stall_escalation_and_cooldown(void) {
    AudioRecoverySignals sig;
    audio_recovery_signals_reset(&sig);
    AudioRecovery ar;
    audio_recovery_state_init(&ar, &sig, true);

    // Verify now_ns == 0 sentinel clamps stall_since_ns to 1 cleanly without underflow.
    AudioRecoveryInput in = {
        .has_stream = true,
        .stalled = true,
        .now_ns = 0,
    };
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_NONE);
    assert(ar.stall_since_ns == 1);

    in.stalled = false;
    in.now_ns = 1000000000ull;
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_NONE);
    assert(ar.stall_since_ns == 0);

    // Start foreground stall at 1.0 s.
    in.stalled = true;
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_NONE);
    in.now_ns = 1300000000ull;
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_NONE);

    // At 350 ms -> single resume kick.
    in.now_ns = 1350000000ull;
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_RESUME_KICK);
    in.now_ns = 1500000000ull;
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_NONE);

    // Recovery clears stall timer before 750 ms threshold.
    in.stalled = false;
    in.now_ns = 1600000000ull;
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_NONE);
    assert(ar.stall_since_ns == 0 && !ar.tried_resume_kick);

    // New stall reaches 750 ms -> full stream reopen.
    in.stalled = true;
    in.now_ns = 2000000000ull;
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_NONE);
    in.now_ns = 2350000000ull;
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_RESUME_KICK);
    in.now_ns = 2750000000ull;
    AudioRecoveryDecision dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_REOPEN && dec.cycle_device && dec.reset_drain);
    assert(strcmp(dec.reason, "foreground stall") == 0);

    // Repeat stall within 2 s cooldown: kick fires at 350 ms, but reopen waits until 4.75 s.
    in.now_ns = 2800000000ull;
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_NONE);
    in.now_ns = 3150000000ull;
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_RESUME_KICK);
    in.now_ns = 3600000000ull;  // 800 ms stalled, but only 850 ms since last reopen (< 2 s)
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_NONE);
    in.now_ns = 4750000000ull;  // 2.0 s since last reopen -> allowed
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_REOPEN && strcmp(dec.reason, "foreground stall") == 0);

    // Device removal during an active stall clears stall_since_ns and tried_resume_kick.
    in.now_ns = 6000000000ull;
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_NONE);
    in.now_ns = 6350000000ull;
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_RESUME_KICK);
    assert(ar.stall_since_ns != 0 && ar.tried_resume_kick);
    audio_recovery_signal_device_removed(&sig);
    audio_recovery_load_signals(&sig, &in.in_bg, &in.resume_gen, &in.removed_gen);
    in.now_ns = 6400000000ull;
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_REOPEN && strcmp(dec.reason, "device removed") == 0);
    assert(ar.stall_since_ns == 0 && !ar.tried_resume_kick);
}

static void test_background_bounce_and_resume_grace(void) {
    AudioRecoverySignals sig;
    audio_recovery_signals_reset(&sig);
    AudioRecovery ar;
    audio_recovery_state_init(&ar, &sig, true);

    // Start a real foreground stall first, then enter background and verify stall state actually clears.
    AudioRecoveryInput in = {
        .has_stream = true,
        .stalled = true,
        .now_ns = 4000000000ull,
    };
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_NONE);
    in.now_ns = 4350000000ull;
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_RESUME_KICK);
    assert(ar.stall_since_ns == 4000000000ull && ar.tried_resume_kick);

    audio_recovery_signal_background(&sig, true);
    audio_recovery_load_signals(&sig, &in.in_bg, &in.resume_gen, &in.removed_gen);
    assert(in.in_bg);
    in.now_ns = 5000000000ull;
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_NONE);
    assert(ar.stall_since_ns == 0 && !ar.tried_resume_kick);

    // Return to foreground: emits immediate kick_on_resume and starts 400 ms grace window.
    audio_recovery_signal_background(&sig, false);
    audio_recovery_load_signals(&sig, &in.in_bg, &in.resume_gen, &in.removed_gen);
    assert(!in.in_bg && in.resume_gen == 1u);
    in.now_ns = 6000000000ull;
    AudioRecoveryDecision dec = audio_recovery_eval(&ar, &in);
    assert(dec.kick_on_resume && dec.action == AUDIO_RECOVERY_NONE);

    // At 360 ms stalled, still inside 400 ms grace window -> wait.
    in.now_ns = 6360000000ull;
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_NONE);

    // Once grace expires (>= 400 ms), resume kick fires.
    in.now_ns = 6400000000ull;
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_RESUME_KICK);

    // Quick bg/fg bounce missed by worker while stalled (> 750 ms old): must reset stall timer and honor 400 ms grace.
    audio_recovery_signal_background(&sig, true);
    audio_recovery_signal_background(&sig, false);
    audio_recovery_load_signals(&sig, &in.in_bg, &in.resume_gen, &in.removed_gen);
    assert(!in.in_bg && in.resume_gen == 2u);
    in.now_ns = 7000000000ull;  // would be 1.0 s past 6.0 s if stall_since_ns weren't cleared
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.kick_on_resume && dec.action == AUDIO_RECOVERY_NONE);
    assert(ar.stall_since_ns == 7000000000ull && !ar.tried_resume_kick);

    // Disconnect during background must NOT be swallowed upon resume and must suppress redundant kick_on_resume.
    audio_recovery_signal_background(&sig, true);
    audio_recovery_signal_device_removed(&sig);
    audio_recovery_load_signals(&sig, &in.in_bg, &in.resume_gen, &in.removed_gen);
    assert(in.in_bg);
    assert(audio_recovery_eval(&ar, &in).action == AUDIO_RECOVERY_NONE);
    audio_recovery_signal_background(&sig, false);
    audio_recovery_load_signals(&sig, &in.in_bg, &in.resume_gen, &in.removed_gen);
    in.now_ns = 8000000000ull;
    dec = audio_recovery_eval(&ar, &in);
    assert(dec.action == AUDIO_RECOVERY_REOPEN && !dec.kick_on_resume && dec.cycle_device);
    assert(strcmp(dec.reason, "device removed") == 0);

    // Mid-session fresh stream init with non-zero generations must NOT spuriously kick or reopen on tick 1.
    AudioRecovery fresh;
    audio_recovery_state_init(&fresh, &sig, true);
    in.stalled = false;
    in.now_ns = 9000000000ull;
    dec = audio_recovery_eval(&fresh, &in);
    assert(dec.action == AUDIO_RECOVERY_NONE && !dec.kick_on_resume);

    // Background/resume while has_stream == false && reopen_pending == true: no kick, retries after 2 s.
    fresh.reopen_pending = true;
    fresh.have_reopen = true;
    fresh.last_reopen_ns = 9000000000ull;
    in.has_stream = false;
    audio_recovery_signal_background(&sig, true);
    audio_recovery_signal_background(&sig, false);
    audio_recovery_load_signals(&sig, &in.in_bg, &in.resume_gen, &in.removed_gen);
    in.now_ns = 9500000000ull;
    dec = audio_recovery_eval(&fresh, &in);
    assert(!dec.kick_on_resume && dec.action == AUDIO_RECOVERY_NONE);
    in.now_ns = 11000000000ull;
    dec = audio_recovery_eval(&fresh, &in);
    assert(dec.action == AUDIO_RECOVERY_REOPEN && strcmp(dec.reason, "retry") == 0);

    // Signals reset clears in_bg, resume_gen, and removed_gen cleanly.
    audio_recovery_signal_background(&sig, true);
    audio_recovery_signals_reset(&sig);
    bool bg_after = true;
    uint32_t rg_after = 99, dg_after = 99;
    audio_recovery_load_signals(&sig, &bg_after, &rg_after, &dg_after);
    assert(!bg_after && rg_after == 0 && dg_after == 0);
}

static void test_env_kill_switches(void) {
    assert(!audio_recovery_env_disabled(NULL, NULL));
    assert(!audio_recovery_env_disabled("0", "1"));
    assert(!audio_recovery_env_disabled(NULL, "1"));
    assert(!audio_recovery_env_disabled(NULL, ""));
    assert(!audio_recovery_env_disabled(NULL, "2"));
    assert(audio_recovery_env_disabled("", NULL));
    assert(audio_recovery_env_disabled("1", NULL));
    assert(audio_recovery_env_disabled("1", "1"));
    assert(audio_recovery_env_disabled(NULL, "0"));
    assert(audio_recovery_env_disabled("0", "0"));
}

int main(void) {
    test_disabled_or_unwanted();
    test_device_removed_deferred_cooldown_and_retry();
    test_sibling_reset_immediate_reopen();
    test_foreground_stall_escalation_and_cooldown();
    test_background_bounce_and_resume_grace();
    test_env_kill_switches();
    printf("test_audio_recovery: all tests passed!\n");
    return 0;
}
