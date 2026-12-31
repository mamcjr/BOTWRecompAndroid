package com.botwrecompandroid;

import java.io.BufferedReader;
import java.io.FileNotFoundException;
import java.io.FileReader;
import java.io.IOException;
import java.util.Locale;

// Battery voltage normalization and current-unit latching for Android power telemetry.
// Some OEM HALs report EXTRA_VOLTAGE in integer Volts (e.g. 4 for 4.48 V) or microvolts, and
// legacy HALs report BATTERY_PROPERTY_CURRENT_NOW in mA instead of Android's documented uA.
final class BatteryPowerEstimator {
    static final long SYSFS_DENIED = Long.MIN_VALUE;

    private static final int MV_MIN = 2500;
    private static final int MV_MAX = 15000;
    private static final long UV_MIN = 2500000L;
    private static final long UV_MAX = 15000000L;

    private int unitScale = 0; // 0: unlatched, 1: uA, 1000: legacy mA HAL
    private int maVotes = 0;
    private boolean loggedLatch = false;
    private boolean loggedVoltageSource = false;
    private String pendingVoltageLog = null;
    private String pendingLatchLog = null;

    private static boolean validCurrent(long v) {
        return v != Long.MIN_VALUE && v != Integer.MIN_VALUE;
    }

    static boolean needsSysfsVoltage(int intentMv) {
        return intentMv < MV_MIN || intentMv > MV_MAX;
    }

    // Reads a numeric sysfs node with a 64-char buffer. On Android ART, SELinux EACCES and missing
    // nodes throw FileNotFoundException (IOException), never SecurityException; latch denial on any
    // I/O failure since /sys/class/power_supply/battery/voltage_now permissions do not change mid-run.
    static long readSysfsLong(String path) {
        try (FileReader fr = new FileReader(path);
             BufferedReader br = new BufferedReader(fr, 64)) {
            String line = br.readLine();
            if (line == null) return -1L;
            return Long.parseLong(line.trim());
        } catch (SecurityException | FileNotFoundException e) {
            return SYSFS_DENIED;
        } catch (IOException e) {
            return SYSFS_DENIED;
        } catch (NumberFormatException e) {
            return -1L;
        }
    }

    // Normalize battery voltage to mV. Standard mV HALs pass straight through; truncated Volts
    // (2..15 V) or microvolt HALs prefer valid sysfs voltage_now when readable.
    static int normalizeBatteryVoltageMv(int intentMv, long sysfsVoltageRaw) {
        if (intentMv >= MV_MIN && intentMv <= MV_MAX) return intentMv;
        if (sysfsVoltageRaw >= UV_MIN && sysfsVoltageRaw <= UV_MAX) {
            return (int) (sysfsVoltageRaw / 1000L);
        }
        if (sysfsVoltageRaw >= MV_MIN && sysfsVoltageRaw <= MV_MAX) {
            return (int) sysfsVoltageRaw;
        }
        if (intentMv >= UV_MIN && intentMv <= UV_MAX) {
            return intentMv / 1000;
        }
        if (intentMv >= 2 && intentMv <= 15) {
            return intentMv * 1000;
        }
        return 0;
    }

    synchronized boolean isUnitLatched() {
        return unitScale != 0;
    }

    synchronized float estimateWatts(int plugged, int intentMv, long sysfsVoltageRaw, long curNow, long curAvg) {
        int mv = normalizeBatteryVoltageMv(intentMv, sysfsVoltageRaw);
        if (!loggedVoltageSource && mv > 0 && mv != intentMv) {
            loggedVoltageSource = true;
            pendingVoltageLog = String.format(Locale.US,
                    "[power] battery voltage source: sysfs=%d intent=%d -> %d mV",
                    sysfsVoltageRaw, intentMv, mv);
        }
        if (mv <= 0) return 0.0f;
        long aNow = validCurrent(curNow) ? Math.abs(curNow) : -1L;
        long aAvg = validCurrent(curAvg) ? Math.abs(curAvg) : -1L;
        // >= 25,000 is physically impossible in mA on a mobile battery, so always latch/self-correct to uA.
        if (aNow >= 25000L || aAvg >= 25000L) {
            if (unitScale != 1) {
                unitScale = 1;
                maVotes = 0;
                loggedLatch = true;
                pendingLatchLog = String.format(Locale.US,
                        "[power] current unit latched: uA (now=%d avg=%d mv=%d)",
                        curNow, curAvg, mv);
            }
        } else if (unitScale == 0) {
            // Legacy mA HALs often return 0 or sentinel when CURRENT_AVERAGE is unimplemented.
            boolean avgOk = aAvg <= 0L || (aAvg > 50L && aAvg < 20000L);
            if (plugged == 0 && aNow > 50L && aNow < 20000L && avgOk) {
                if (++maVotes >= 3) {
                    unitScale = 1000;
                    if (!loggedLatch) {
                        loggedLatch = true;
                        pendingLatchLog = String.format(Locale.US,
                                "[power] current unit latched: mA (now=%d avg=%d mv=%d)",
                                curNow, curAvg, mv);
                    }
                }
            } else {
                maVotes = 0;
            }
        }
        if (plugged != 0 || aNow <= 0L || unitScale == 0) return 0.0f;
        return (float) ((aNow * (double) unitScale) * (double) mv / 1e9);
    }

    synchronized String consumeVoltageLog() {
        String s = pendingVoltageLog;
        pendingVoltageLog = null;
        return s;
    }

    synchronized String consumeLatchLog() {
        String s = pendingLatchLog;
        pendingLatchLog = null;
        return s;
    }
}
