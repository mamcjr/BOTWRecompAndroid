package com.botwrecompandroid;

import android.app.Service;
import android.content.Intent;
import android.os.Binder;
import android.os.IBinder;
import android.util.Log;

/**
 * The NPU helper of S2NSR and S2NFG, in the app's :npu process: it loads libs2nsr.so (android/s2nsr/s2nsr_helper.c), the only code that opens Qualcomm's QNN
 * runtime, which listens on the abstract socket S2nsr.socket names. The game's process binds this service at its start (S2nsr.setup), so the helper lives as
 * long as the game; its host builds and runs the networks through the socket (runtime/nvn/vulkan/s2nsr_proto.h). The helper's process ends when the game's
 * sessions end, and a binding starts a fresh one. Neither libmain nor SDL is loaded here.
 */
public final class S2nsrService extends Service {
    private static native int nativeStart(String socketName);

    @Override public void onCreate() {
        super.onCreate();
        try {
            System.loadLibrary("s2nsr");
            int e = nativeStart(S2nsr.socket(this));
            if (e != 0) Log.e("s2nsr", "the helper's socket was not opened: errno " + e);
        } catch (UnsatisfiedLinkError e) {
            Log.e("s2nsr", "libs2nsr.so is not in this APK (built without -PbotwQnn): " + e);
        }
    }

    @Override public IBinder onBind(Intent intent) { return new Binder(); }
}
