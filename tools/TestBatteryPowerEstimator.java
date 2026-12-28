package com.botwrecompandroid;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;

// Standalone JVM tests for BatteryPowerEstimator (compile with BatteryPowerEstimator.java).
public final class TestBatteryPowerEstimator {
    private static int failures = 0;

    private static void checkInt(String name, int got, int want) {
        if (got != want) {
            System.out.println("FAIL " + name + ": got=" + got + " want=" + want);
            failures++;
        }
    }

    private static void checkLong(String name, long got, long want) {
        if (got != want) {
            System.out.println("FAIL " + name + ": got=" + got + " want=" + want);
            failures++;
        }
    }

    private static void checkFloatNear(String name, float got, float want, float eps) {
        if (Math.abs(got - want) > eps) {
            System.out.println("FAIL " + name + ": got=" + got + " want=" + want);
            failures++;
        }
    }

    private static void checkTrue(String name, boolean cond) {
        if (!cond) {
            System.out.println("FAIL " + name);
            failures++;
        }
    }

    private static void testVoltageNormalizationAndBounds() {
        // Standard Android mV HAL passes through unchanged and never triggers sysfs probe.
        checkTrue("needs_sysfs_4250", !BatteryPowerEstimator.needsSysfsVoltage(4250));
        checkTrue("needs_sysfs_2500", !BatteryPowerEstimator.needsSysfsVoltage(2500));
        checkTrue("needs_sysfs_15000", !BatteryPowerEstimator.needsSysfsVoltage(15000));
        checkTrue("needs_sysfs_2499", BatteryPowerEstimator.needsSysfsVoltage(2499));
        checkTrue("needs_sysfs_4", BatteryPowerEstimator.needsSysfsVoltage(4));
        checkTrue("needs_sysfs_15001", BatteryPowerEstimator.needsSysfsVoltage(15001));

        checkInt("mv_standard", BatteryPowerEstimator.normalizeBatteryVoltageMv(4250, -1L), 4250);
        checkInt("mv_standard_ignores_sysfs", BatteryPowerEstimator.normalizeBatteryVoltageMv(4250, 4480000L), 4250);
        checkInt("mv_min_boundary", BatteryPowerEstimator.normalizeBatteryVoltageMv(2500, -1L), 2500);
        checkInt("mv_max_boundary", BatteryPowerEstimator.normalizeBatteryVoltageMv(15000, -1L), 15000);

        // Oppo/ColorOS integer Volts HAL prefers sysfs voltage_now (uV or mV) and falls back to V*1000.
        checkInt("volts_with_sysfs_uv", BatteryPowerEstimator.normalizeBatteryVoltageMv(4, 4480000L), 4480);
        checkInt("volts_with_sysfs_mv", BatteryPowerEstimator.normalizeBatteryVoltageMv(4, 4480L), 4480);
        checkInt("volts_with_3s_sysfs_uv", BatteryPowerEstimator.normalizeBatteryVoltageMv(12, 12600000L), 12600);
        checkInt("volts_sysfs_denied_fallback", BatteryPowerEstimator.normalizeBatteryVoltageMv(4, -1L), 4000);
        checkInt("volts_min_2", BatteryPowerEstimator.normalizeBatteryVoltageMv(2, -1L), 2000);
        checkInt("volts_max_15", BatteryPowerEstimator.normalizeBatteryVoltageMv(15, -1L), 15000);
        checkInt("volts_dual_cell", BatteryPowerEstimator.normalizeBatteryVoltageMv(8, -1L), 8000);

        // Direct microvolts leaked in EXTRA_VOLTAGE (single-cell & 2S/3S packs).
        checkInt("intent_uv_1s", BatteryPowerEstimator.normalizeBatteryVoltageMv(4200000, -1L), 4200);
        checkInt("intent_uv_2s", BatteryPowerEstimator.normalizeBatteryVoltageMv(8400000, -1L), 8400);
        checkInt("intent_uv_prefers_sysfs", BatteryPowerEstimator.normalizeBatteryVoltageMv(4200000, 4350000L), 4350);

        // Invalid / out-of-range boundaries.
        checkInt("volts_1_rejected", BatteryPowerEstimator.normalizeBatteryVoltageMv(1, -1L), 0);
        checkInt("volts_16_rejected", BatteryPowerEstimator.normalizeBatteryVoltageMv(16, -1L), 0);
        checkInt("centivolt_420_rejected_without_sysfs", BatteryPowerEstimator.normalizeBatteryVoltageMv(420, -1L), 0);
        checkInt("centivolt_420_uses_sysfs", BatteryPowerEstimator.normalizeBatteryVoltageMv(420, 4210000L), 4210);
        checkInt("zero_with_sysfs_uv", BatteryPowerEstimator.normalizeBatteryVoltageMv(0, 3950000L), 3950);
        checkInt("zero_no_sysfs", BatteryPowerEstimator.normalizeBatteryVoltageMv(0, -1L), 0);
        checkInt("negative_no_sysfs", BatteryPowerEstimator.normalizeBatteryVoltageMv(-1, -1L), 0);
        checkInt("sysfs_uv_low_boundary_rejected", BatteryPowerEstimator.normalizeBatteryVoltageMv(0, 2499999L), 0);
        checkInt("sysfs_uv_high_boundary_rejected", BatteryPowerEstimator.normalizeBatteryVoltageMv(0, 15000001L), 0);
        checkInt("sysfs_mv_low_boundary_rejected", BatteryPowerEstimator.normalizeBatteryVoltageMv(0, 2499L), 0);
        checkInt("sysfs_mv_high_boundary_rejected", BatteryPowerEstimator.normalizeBatteryVoltageMv(0, 15001L), 0);
        checkInt("bogus_sysfs_falls_back_to_volts", BatteryPowerEstimator.normalizeBatteryVoltageMv(4, 123L), 4000);
    }

    private static void testSysfsReadAndDenialLatch() throws IOException {
        // Missing/denied node must return SYSFS_DENIED so the caller latches sysfsVoltageDenied on tick 1.
        long missing = BatteryPowerEstimator.readSysfsLong("/nonexistent/botwrecomp/voltage_now");
        checkLong("sysfs_missing_returns_denied", missing, BatteryPowerEstimator.SYSFS_DENIED);

        File tmp = File.createTempFile("botw_voltage_test", ".txt");
        try {
            try (FileOutputStream fos = new FileOutputStream(tmp)) {
                fos.write("4482000\n".getBytes(StandardCharsets.US_ASCII));
            }
            checkLong("sysfs_valid_uv", BatteryPowerEstimator.readSysfsLong(tmp.getPath()), 4482000L);

            try (FileOutputStream fos = new FileOutputStream(tmp)) {
                fos.write("not-a-number\n".getBytes(StandardCharsets.US_ASCII));
            }
            checkLong("sysfs_parse_error_returns_neg1", BatteryPowerEstimator.readSysfsLong(tmp.getPath()), -1L);
        } finally {
            tmp.delete();
        }
    }

    private static void testMicroAmpLatchAndLowCurrentHold() {
        BatteryPowerEstimator est = new BatteryPowerEstimator();
        checkTrue("unlatched_initially", !est.isUnitLatched());

        // Oppo PLG110: EXTRA_VOLTAGE=4 (sysfs denied -> 4000 mV), current=-1125000 uA -> 4.50 W.
        float w = est.estimateWatts(0, 4, -1L, -1125000L, -1100000L);
        checkFloatNear("ua_volts_watts", w, 4.50f, 0.01f);
        checkTrue("latched_after_ua", est.isUnitLatched());
        String vLog = est.consumeVoltageLog();
        String lLog = est.consumeLatchLog();
        checkTrue("voltage_log_emitted_once", vLog != null && vLog.contains("4000 mV"));
        checkTrue("voltage_log_cleared", est.consumeVoltageLog() == null);
        checkTrue("latch_log_emitted_once", lLog != null && lLog.contains("uA"));
        checkTrue("latch_log_cleared", est.consumeLatchLog() == null);

        // Subsequent low-current reading on a uA device must stay in uA (15000 uA * 4000 mV = 0.06 W, NOT 60 W).
        checkFloatNear("ua_post_latch_low_current", est.estimateWatts(0, 4, -1L, -15000L, Long.MIN_VALUE), 0.06f, 0.005f);

        // Plugged in (> 0) and unknown (-1) must return 0.0f W.
        checkFloatNear("plugged_zero", est.estimateWatts(2, 4, -1L, -1125000L, Long.MIN_VALUE), 0.0f, 1e-6f);
        checkFloatNear("plugged_unknown_zero", est.estimateWatts(-1, 4, -1L, -1125000L, Long.MIN_VALUE), 0.0f, 1e-6f);

        // Standard mV device must emit zero voltage-source log.
        BatteryPowerEstimator std = new BatteryPowerEstimator();
        checkFloatNear("std_mv_ua", std.estimateWatts(0, 4250, -1L, -1000000L, -1000000L), 4.25f, 0.01f);
        checkTrue("std_mv_no_voltage_log", std.consumeVoltageLog() == null);
    }

    private static void testLegacyMilliAmpVotingAndSelfCorrection() {
        BatteryPowerEstimator est = new BatteryPowerEstimator();
        // Plugged-in low-current readings must never vote for mA.
        for (int i = 0; i < 5; i++) {
            checkFloatNear("plugged_no_ma_vote_" + i, est.estimateWatts(1, 4200, -1L, 800L, 800L), 0.0f, 1e-6f);
        }
        // Two mA-range readings interrupted by dead zone (22000) must reset maVotes so 3rd does not prematurely latch.
        checkFloatNear("ma_pre_1", est.estimateWatts(0, 4000, -1L, -1000L, 0L), 0.0f, 1e-6f);
        checkFloatNear("ma_pre_2", est.estimateWatts(0, 4000, -1L, -1000L, 0L), 0.0f, 1e-6f);
        checkFloatNear("ma_deadzone_resets", est.estimateWatts(0, 4000, -1L, -22000L, 0L), 0.0f, 1e-6f);
        checkFloatNear("ma_after_reset_1", est.estimateWatts(0, 4000, -1L, -1000L, 0L), 0.0f, 1e-6f);
        checkFloatNear("ma_after_reset_2", est.estimateWatts(0, 4000, -1L, -1000L, Long.MIN_VALUE), 0.0f, 1e-6f);
        checkTrue("still_unlatched_after_2", !est.isUnitLatched());
        // 3rd consecutive off-charger mA reading (with curAvg == 0) latches mA -> 4.00 W.
        checkFloatNear("ma_vote_3_latched", est.estimateWatts(0, 4000, -1L, -1000L, 0L), 4.00f, 0.01f);
        checkTrue("ma_is_latched", est.isUnitLatched());
        String lLog = est.consumeLatchLog();
        checkTrue("ma_latch_log", lLog != null && lLog.contains("mA"));

        // Self-correction: if a real uA device ever false-latched mA, >= 25000 must override to uA immediately.
        checkFloatNear("ma_to_ua_self_correct", est.estimateWatts(0, 4000, -1L, -1200000L, Long.MIN_VALUE), 4.80f, 0.01f);
        String corrLog = est.consumeLatchLog();
        checkTrue("ma_to_ua_log", corrLog != null && corrLog.contains("uA"));

        // Mixed curNow (mA-looking) + curAvg (>= 25000 uA) must latch uA immediately.
        BatteryPowerEstimator mixed = new BatteryPowerEstimator();
        checkFloatNear("mixed_avg_latches_ua", mixed.estimateWatts(0, 4000, -1L, -1000L, -1000000L), 0.004f, 0.001f);
        checkTrue("mixed_latched_ua", mixed.consumeLatchLog().contains("uA"));

        // curAvg outside (50, 20000) (e.g. 30 or 20000) blocks mA vote.
        BatteryPowerEstimator blocked = new BatteryPowerEstimator();
        for (int i = 0; i < 4; i++) {
            checkFloatNear("avg_blocks_ma_" + i, blocked.estimateWatts(0, 4000, -1L, -1000L, -30L), 0.0f, 1e-6f);
        }
        checkTrue("avg_30_never_latched", !blocked.isUnitLatched());
    }

    private static void testInvalidSentinels() {
        BatteryPowerEstimator est = new BatteryPowerEstimator();
        checkFloatNear("invalid_voltage_zero", est.estimateWatts(0, 0, -1L, -1000000L, -1000000L), 0.0f, 1e-6f);
        checkFloatNear("invalid_current_min_long", est.estimateWatts(0, 4000, -1L, Long.MIN_VALUE, Long.MIN_VALUE), 0.0f, 1e-6f);
        checkFloatNear("invalid_current_min_int", est.estimateWatts(0, 4000, -1L, Integer.MIN_VALUE, Integer.MIN_VALUE), 0.0f, 1e-6f);
        // Plugged in with uA current still latches uA cleanly while returning 0.0f.
        checkFloatNear("plugged_latches_ua", est.estimateWatts(2, 4000, -1L, -500000L, -500000L), 0.0f, 1e-6f);
        checkTrue("plugged_ua_is_latched", est.isUnitLatched());
        checkFloatNear("zero_current_post_latch", est.estimateWatts(0, 4000, -1L, 0L, 0L), 0.0f, 1e-6f);
    }

    public static void main(String[] args) throws IOException {
        testVoltageNormalizationAndBounds();
        testSysfsReadAndDenialLatch();
        testMicroAmpLatchAndLowCurrentHold();
        testLegacyMilliAmpVotingAndSelfCorrection();
        testInvalidSentinels();
        if (failures > 0) {
            System.out.println("TestBatteryPowerEstimator: " + failures + " failure(s)");
            System.exit(1);
        }
        System.out.println("TestBatteryPowerEstimator: all passed");
    }
}
