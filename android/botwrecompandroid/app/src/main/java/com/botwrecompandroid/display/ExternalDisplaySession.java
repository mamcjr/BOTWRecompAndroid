package com.botwrecompandroid.display;

import android.app.Activity;
import android.app.Presentation;
import android.content.Context;
import android.graphics.Color;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.Display;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.Window;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.hardware.display.DisplayManager;
import android.widget.FrameLayout;

import java.io.File;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.atomic.AtomicLong;

/** Main-looper owned, single Presentation. No Activity launch or global display/brightness settings. */
public final class ExternalDisplaySession implements DisplayManager.DisplayListener {
    public interface Callbacks {
        void destinationsChanged(List<Display> displays);
        // Borrowed Surface, usable until surfaceLost. Asynchronous native consumers acquire
        // their own ANativeWindow ref and tag all work with this generation.
        void surfaceReady(long generation, Surface surface, int width, int height);
        void surfaceLost(long generation);
        void status(String message);
        default void setupState(String state) {}
        // User pressed Return, or a live output disappeared. Called before native revocation.
        default void returnToTabletRequested() {}
    }

    private static final String TAG = "BotwExtDisplay";
    private final Activity activity;
    private final FrameLayout root;
    private final DisplayManager manager;
    private final Callbacks callbacks;
    private Presentation presentation;
    private FrameLayout controls;
    private SurfaceView activeView;
    private float previousBrightness;
    private boolean previousKeepAwake;
    private int previousBarsVisible, previousBarsBehavior;
    private boolean savedBars;
    private boolean observing;
    private int destination = Display.INVALID_DISPLAY;
    private static final AtomicLong serial = new AtomicLong();
    private long generation;
    private int surfaceWidth, surfaceHeight, modeWidth, modeHeight;
    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private long surfaceRevision;

    public ExternalDisplaySession(Activity activity, FrameLayout root, Callbacks callbacks) {
        this.activity = activity;
        this.root = root;
        this.callbacks = callbacks;
        this.manager = (DisplayManager) activity.getSystemService(Context.DISPLAY_SERVICE);
    }

    // A small app-local file is easier to export than logcat on an unrooted phone.
    private void trace(String message) {
        Log.i(TAG, message);
        File dir = activity.getExternalFilesDir(null);
        if (dir == null) return;
        File file = new File(dir, "rayneo-output.txt");
        try (FileOutputStream out = new FileOutputStream(file, file.length() < 128 * 1024)) {
            out.write((android.os.SystemClock.elapsedRealtime() + " " + message + "\n").getBytes(StandardCharsets.UTF_8));
        } catch (java.io.IOException e) { Log.w(TAG, "Unable to write external display diagnostic", e); }
    }

    private static void checkMain() {
        if (Looper.myLooper() != Looper.getMainLooper()) {
            throw new IllegalStateException("External display operation off main looper");
        }
    }

    public void startObserving() {
        checkMain();
        if (observing) return;
        observing = true;
        manager.registerDisplayListener(this, new Handler(Looper.getMainLooper()));
        refresh();
    }

    public void stopObserving() {
        checkMain();
        if (observing) {
            observing = false;
            manager.unregisterDisplayListener(this);
        }
        stop(null);
    }

    public static boolean isPresentationTarget(Display d) {
        return d != null && d.isValid() && d.getDisplayId() != Display.DEFAULT_DISPLAY
                && d.getState() == Display.STATE_ON && (d.getFlags() & Display.FLAG_PRIVATE) == 0;
    }

    public static boolean isGameExtent(int width, int height) {
        return width > 0 && height > 0 && (long) width * 9 == (long) height * 16;
    }

    /** Preserve a real landscape mode. Camera/HUD aspect is handled by the renderer.
     * Avoid starting a resolution/refresh mode-switch race. */
    public static Display.Mode gameMode(Display display) {
        if (!isPresentationTarget(display)) return null;
        Display.Mode current = display.getMode();
        return current != null && current.getPhysicalHeight() > 0 && current.getPhysicalWidth() >= current.getPhysicalHeight()
                ? current : null;
    }

    private List<Display> destinations() {
        List<Display> result = new ArrayList<>();
        for (Display d : manager.getDisplays(DisplayManager.DISPLAY_CATEGORY_PRESENTATION)) {
            if (isPresentationTarget(d)) result.add(d);
        }
        return result;
    }

    private void refresh() {
        if (!observing) return;
        List<Display> displays = destinations();
        for (Display d : manager.getDisplays()) {
            Display.Mode m = d.getMode();
            trace("display id=" + d.getDisplayId() + " name=" + d.getName()
                    + " flags=0x" + Integer.toHexString(d.getFlags()) + " state=" + d.getState()
                    + " presentation=" + displays.stream().anyMatch(candidate -> candidate.getDisplayId() == d.getDisplayId()) + " mode=" + m);
        }
        if (presentation != null) {
            Display selected = displays.stream().filter(d -> d.getDisplayId() == destination).findFirst().orElse(null);
            if (selected == null) {
                closeLostDisplay("External display disconnected or unavailable.");
            } else if (generation != 0) {
                Display.Mode actual = selected.getMode();
                if (actual.getPhysicalWidth() != modeWidth || actual.getPhysicalHeight() != modeHeight)
                    closeLostDisplay("Independent output ended [DISPLAY_MODE_CHANGED]. Reopen on tablet.");
            }
        }
        callbacks.destinationsChanged(displays);
    }

    @Override public void onDisplayAdded(int id) { refresh(); }
    @Override public void onDisplayChanged(int id) { refresh(); }
    @Override public void onDisplayRemoved(int id) {
        if (id == destination) closeLostDisplay("External display disconnected.");
        refresh();
    }

    private void closeLostDisplay(String status) {
        if (controls != null) callbacks.returnToTabletRequested();
        stop(status);
    }

    public void select(int id) {
        checkMain();
        if (!observing) return;
        if (presentation != null && destination == id) return;
        Display display = destinations().stream().filter(d -> d.getDisplayId() == id).findFirst().orElse(null);
        if (display == null) {
            callbacks.status("Independent output unavailable [NO_PRESENTATION]. Using tablet output.");
            return;
        }
        stop(null);

        Display.Mode mode = gameMode(display);
        if (mode == null) {
            callbacks.status("Independent output unavailable [INVALID_DISPLAY_MODE]. Using tablet output.");
            return;
        }
        Presentation next = new Presentation(activity, display,
                android.R.style.Theme_Black_NoTitleBar_Fullscreen);
        Window output = next.getWindow();
        output.setDecorFitsSystemWindows(false);
        trace("Independent display " + id + " current mode " + mode);
        callbacks.setupState("WAITING_SURFACE display=" + id + " mode=" + mode);
        // No second Activity and no focused dialog: SDL/gamepad events should stay on the handset.
        next.getWindow().addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                | WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE
                | WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        SurfaceView view = new SurfaceView(next.getContext());
        view.setFocusable(false);
        view.setFocusableInTouchMode(false);
        FrameLayout externalRoot = new FrameLayout(next.getContext());
        externalRoot.setBackgroundColor(Color.BLACK);
        externalRoot.addView(view, new FrameLayout.LayoutParams(-1, -1));
        next.setContentView(externalRoot);
        activeView = view;
        next.getWindow().setLayout(WindowManager.LayoutParams.MATCH_PARENT, WindowManager.LayoutParams.MATCH_PARENT);
        view.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override public void surfaceCreated(SurfaceHolder holder) {}
            @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
                Surface surface = holder.getSurface();
                if (presentation != next || !surface.isValid() || width <= 0 || height <= 0) return;
                if (generation != 0 && surfaceWidth == width && surfaceHeight == height) return;
                dropSurface();
                if (presentation != next) return;
                surfaceWidth = width;
                surfaceHeight = height;
                final long revision = surfaceRevision;
                callbacks.setupState("SETTLING_SURFACE display=" + id + " surface=" + width + "x" + height);
                // Layout/insets can yield several startup callbacks. Publish only the
                // latest still-live Surface after a short quiet interval.
                mainHandler.postDelayed(() -> {
                    if (presentation != next || surfaceRevision != revision || !surface.isValid()
                            || !isPresentationTarget(display)) return;
                    Display bound = view.getDisplay();
                    if (bound == null || bound.getDisplayId() != id || !isGameExtent(width, height)) {
                        closeLostDisplay("Independent output unavailable [DISPLAY_SURFACE_MISMATCH] display=" + id
                                + " actual=" + (bound != null ? bound.getDisplayId() : -1)
                                + " extent=" + width + "x" + height);
                        return;
                    }
                    Display.Mode actual = display.getMode();
                    trace("Surface bound to display=" + bound.getDisplayId()
                            + " extent=" + width + "x" + height + " physical=" + actual);
                    modeWidth = actual.getPhysicalWidth();
                    modeHeight = actual.getPhysicalHeight();
                    generation = serial.incrementAndGet();
                    callbacks.setupState("SURFACE_READY display=" + id + " surface=" + width + "x" + height);
                    callbacks.surfaceReady(generation, surface, width, height);
                }, 250);
            }
            @Override public void surfaceDestroyed(SurfaceHolder holder) {
                if (presentation == next) closeLostDisplay("External display surface closed.");
            }
        });
        next.setOnDismissListener(dialog -> {
            if (presentation == next) closeLostDisplay("External display closed.");
        });
        destination = id;
        presentation = next;
        try {
            next.show();
            output.setLayout(WindowManager.LayoutParams.MATCH_PARENT, WindowManager.LayoutParams.MATCH_PARENT);
            WindowInsetsController insets = output.getInsetsController();
            if (insets != null) insets.hide(WindowInsets.Type.systemBars());
            mainHandler.postDelayed(() -> {
                if (presentation == next && generation == 0) closeLostDisplay("External display surface timed out. Using tablet output.");
            }, 5000);
        } catch (WindowManager.InvalidDisplayException | WindowManager.BadTokenException ex) {
            Log.w(TAG, "Display changed before Presentation.show", ex);
            stop("Independent output unavailable [PRESENTATION_WINDOW_REFUSED]. Using tablet output.");
        }
    }

    /** Call on the main looper only after a frame successfully reached this generation. */
    public boolean firstFrame(long frameGeneration) {
        checkMain();
        if (generation == 0 || frameGeneration != generation || presentation == null) return false;
        if (controls != null) return true;
        Display bound = activeView == null ? null : activeView.getDisplay();
        if (bound == null || bound.getDisplayId() != destination
                || !activeView.getHolder().getSurface().isValid()) {
            closeLostDisplay("Independent output unavailable [PRESENT_BINDING_LOST].");
            return false;
        }
        trace("Native external game frame presented generation=" + frameGeneration
                + " logical display=" + destination + " extent=" + surfaceWidth + "x" + surfaceHeight);
        Window local = activity.getWindow();
        WindowManager.LayoutParams params = local.getAttributes();
        previousBrightness = params.screenBrightness;
        previousKeepAwake = (params.flags & WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON) != 0;
        local.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        params = local.getAttributes();
        params.screenBrightness = 0.0f;
        local.setAttributes(params);

        // Solid, opaque black on the handset only; keep the OS's normal escape gestures.
        // A black OLED pixel emits no light, but this does not power off the display controller.
        WindowInsetsController localInsets = local.getInsetsController();
        WindowInsets currentInsets = local.getDecorView().getRootWindowInsets();
        savedBars = localInsets != null && currentInsets != null;
        if (savedBars) {
            previousBarsVisible = 0;
            if (currentInsets.isVisible(WindowInsets.Type.statusBars())) previousBarsVisible |= WindowInsets.Type.statusBars();
            if (currentInsets.isVisible(WindowInsets.Type.navigationBars())) previousBarsVisible |= WindowInsets.Type.navigationBars();
            previousBarsBehavior = localInsets.getSystemBarsBehavior();
            localInsets.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            localInsets.hide(WindowInsets.Type.systemBars());
        }
        controls = new FrameLayout(activity);
        controls.setBackgroundColor(Color.BLACK);
        controls.setClickable(true);
        controls.setFocusable(false);
        controls.setFocusableInTouchMode(false);
        controls.setDescendantFocusability(ViewGroup.FOCUS_BLOCK_DESCENDANTS);
        root.addView(controls, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        return true;
    }

    public boolean isCurrent(long value) { checkMain(); return value != 0 && generation == value && presentation != null; }

    private void restoreLocal() {
        if (controls == null) return;
        root.removeView(controls);
        controls = null;
        Window local = activity.getWindow();
        WindowManager.LayoutParams params = local.getAttributes();
        params.screenBrightness = previousBrightness;
        local.setAttributes(params);
        if (!previousKeepAwake) local.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        WindowInsetsController localInsets = local.getInsetsController();
        if (savedBars && localInsets != null) {
            localInsets.setSystemBarsBehavior(previousBarsBehavior);
            localInsets.hide(WindowInsets.Type.systemBars() & ~previousBarsVisible);
            if (previousBarsVisible != 0) localInsets.show(previousBarsVisible);
        }
        savedBars = false;
    }

    private void dropSurface() {
        ++surfaceRevision;
        long lost = generation;
        if (lost != 0) trace("Surface generation revoked=" + lost);
        generation = 0;
        surfaceWidth = surfaceHeight = modeWidth = modeHeight = 0;
        restoreLocal();
        if (lost != 0) callbacks.surfaceLost(lost);
    }

    public void stop(String message) {
        checkMain();
        Presentation old = presentation;
        presentation = null;
        destination = Display.INVALID_DISPLAY;
        dropSurface();
        if (old != null) old.dismiss();
        activeView = null;
        if (message != null) { trace(message); callbacks.setupState(message); callbacks.status(message); }
    }
}
