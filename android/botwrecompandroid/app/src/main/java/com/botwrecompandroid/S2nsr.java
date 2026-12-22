package com.botwrecompandroid;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.system.Os;
import android.util.Log;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Locale;

/**
 * S2NSR (upscaling) and S2NFG (frame generation) on the Snapdragon NPU: the app's side. Offered only when the APK has QNN's runtime (BuildConfig.BOTW_QNN,
 * build.gradle.kts botwQnn) and the phone's SoC has a Hexagon NPU the APK has a skeleton for. The host (runtime/nvn/vulkan/npu_client.c) learns it from the
 * environment: LARECOMP_NPU_SOCK, LARECOMP_NPU_DIR and LARECOMP_S2NSR_WEIGHTS / LARECOMP_S2NFG_WEIGHTS, the trained weights: the player's own in
 * &lt;external files&gt;/npu/ (s2nsr.ndsw, s2nfg.nfgw), else S2NSR's of the APK (assets/npu/s2nsr.ndsw, build.gradle.kts botwS2nsr).
 * Nothing more happens until the host first connects (start, from npu_client.c): with S2NSR and S2NFG off there is no :npu process and nothing is unpacked.
 * The runtime is unpacked from assets/qnn/ (&lt;name&gt;.so.qnn: deflated in the APK) into the cache folder, once per installed APK, on a thread of its own,
 * and only then is the helper's service bound (S2nsrService, the :npu process: QNN is never loaded in the game's process).
 */
final class S2nsr {
    private S2nsr() {}

    private static final String TAG = "BOTWRecompAndroid";

    /** SoC (Build.SOC_MODEL) to its Hexagon version, the ones the APK has a stub and skeleton for */
    private static final String[][] HEXAGON = {{"SM8550", "73"}, {"SM8650", "75"}, {"SM8750", "79"}, {"SM8850", "81"}};

    /** The phone's Hexagon version ("79"), or null when the APK has nothing for its SoC */
    private static String hexagon() {
        if (Build.VERSION.SDK_INT < 31 || Build.SOC_MODEL == null) return null;
        String soc = Build.SOC_MODEL.toUpperCase(Locale.ROOT);
        for (String[] h : HEXAGON) if (soc.startsWith(h[0])) return h[1];
        return null;
    }

    /** The NPU helper's abstract socket name; the package's own, so the two APKs (standard, antutu) differ */
    static String socket(Context c) { return c.getPackageName() + ".s2nsr"; }

    private static final ServiceConnection BOUND = new ServiceConnection() {  // (only keeps the helper's process alive; nothing goes through it)
        @Override public void onServiceConnected(ComponentName n, IBinder b) {}
        @Override public void onServiceDisconnected(ComponentName n) {}
    };
    private static String hexagon;     // (set by setup: the NPU can be used)
    private static boolean started;

    /**
     * From the activity's onCreate, before the native code starts (the environment is not to be changed under it): sets the lines above. Does nothing when the NPU can't be used, and never throws: the game starts the same either way.
     */
    static void setup(Context context) {
        try {
            if (!BuildConfig.BOTW_QNN || hexagon != null) return;
            String hex = hexagon();
            if (hex == null) {
                Log.i(TAG, "NPU: no supported Snapdragon NPU (Hexagon v73, v75, v79 and v81 are)");
                return;
            }
            Context c = context.getApplicationContext();
            File dir = new File(c.getCacheDir(), "qnn");
            Os.setenv("LARECOMP_NPU_SOCK", socket(c), true);
            Os.setenv("LARECOMP_NPU_DIR", dir.getAbsolutePath(), true);
            File ext = c.getExternalFilesDir(null);
            ownNet(c);
            if (ext != null) {  // (after the APK's: the player's file wins)
                weights("LARECOMP_S2NSR_WEIGHTS", new File(ext, "npu/s2nsr.ndsw"));
                weights("LARECOMP_S2NFG_WEIGHTS", new File(ext, "npu/s2nfg.nfgw"));
            }
            hexagon = hex;
        } catch (Exception e) {
            Log.e(TAG, "NPU: not set up: " + e);
        }
    }

    /** The host's first use of the NPU: unpacks QNN and binds the helper's service, in the background. Any thread; later calls do nothing */
    static synchronized void start(Context context) {
        if (hexagon == null || started) return;
        started = true;
        String hex = hexagon;
        Context c = context.getApplicationContext();
        File dir = new File(c.getCacheDir(), "qnn");
        // (the first time after an install writes ~120 MB. The host waits for the helper's socket, up to 10 s a try)
        new Thread(() -> {
            if (!unpack(c, dir, hex)) return;
            new Handler(Looper.getMainLooper()).post(() -> {
                try {
                    if (!c.bindService(new Intent(c, S2nsrService.class), BOUND, Context.BIND_AUTO_CREATE))
                        Log.e(TAG, "NPU: the helper's service (S2nsrService) was not bound");
                } catch (RuntimeException e) {
                    Log.e(TAG, "NPU: the helper's service was not bound: " + e);
                }
            });
        }, "npu-unpack").start();
    }

    /** The APK's own S2NSR network, as a file the native code can open; none in a build without one */
    private static void ownNet(Context c) {
        File f = new File(c.getFilesDir(), "s2nsr.ndsw");
        try (InputStream in = c.getAssets().open("npu/s2nsr.ndsw")) {
            Files.copy(in, f.toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
            weights("LARECOMP_S2NSR_WEIGHTS", f);
        } catch (java.io.FileNotFoundException e) {
            Log.i(TAG, "NPU: no S2NSR network in this APK");
        } catch (Exception e) {
            Log.e(TAG, "NPU: the S2NSR network was not copied: " + e);
        }
    }

    private static void weights(String name, File file) throws android.system.ErrnoException {
        if (file.isFile()) Os.setenv(name, file.getAbsolutePath(), true);
    }

    /** assets/qnn/ (the phone's Hexagon only) into dir, unless the stamp says this install's files are there already */
    private static boolean unpack(Context c, File dir, String hex) {
        File stamp = new File(dir, "stamp.txt");
        String[] names = {"libQnnHtp.so", "libQnnHtpPrepare.so", "libQnnHtpV" + hex + "Stub.so", "libQnnHtpV" + hex + "Skel.so"};
        try {
            // (the update time too: a rebuilt APK may keep its versionCode)
            String want = c.getPackageManager().getPackageInfo(c.getPackageName(), 0).lastUpdateTime + " v" + hex + "\n";
            boolean ok = stamp.isFile() && want.equals(new String(Files.readAllBytes(stamp.toPath()), StandardCharsets.UTF_8));
            for (String n : names) ok &= new File(dir, n).isFile();
            if (ok) return true;
            if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot make " + dir);
            stamp.delete();
            for (String n : names) copy(c, "qnn/" + n + ".qnn", new File(dir, n));
            Files.write(stamp.toPath(), want.getBytes(StandardCharsets.UTF_8));
            return true;
        } catch (Exception e) {
            Log.e(TAG, "NPU: QNN's runtime was not unpacked into " + dir + ": " + e);
            return false;
        }
    }

    /** An asset into a file (through &lt;file&gt;.part, so a stopped copy never leaves a short file under the name) */
    private static void copy(Context c, String asset, File to) throws IOException {
        File tmp = new File(to.getPath() + ".part");
        byte[] buf = new byte[1 << 16];
        try (InputStream in = c.getAssets().open(asset); OutputStream out = new FileOutputStream(tmp)) {
            for (int r; (r = in.read(buf)) > 0; ) out.write(buf, 0, r);
        }
        if (!tmp.renameTo(to)) throw new IOException("cannot rename " + tmp);
    }
}
