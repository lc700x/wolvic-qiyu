/* -*- Mode: Java; c-basic-offset: 4; tab-width: 4; indent-tabs-mode: nil; -*-
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

package com.igalia.wolvic;

import android.app.NativeActivity;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.Bundle;
import android.util.Log;
import android.view.View;
import android.view.WindowManager;

import com.igalia.wolvic.ui.widgets.WidgetManagerDelegate;
import com.igalia.wolvic.utils.DeviceType;
import com.igalia.wolvic.utils.SystemUtils;

public class PlatformActivity extends NativeActivity {
    static String LOGTAG = SystemUtils.createLogtag(PlatformActivity.class);

    static boolean loadQiyuLibrary(String name) {
        try {
            System.loadLibrary(name);
            Log.i(LOGTAG, "Loaded QIYU/SXR library " + name);
            return true;
        } catch (Throwable t) {
            Log.w(LOGTAG, "Optional QIYU/SXR library " + name + " unavailable: " + t);
            return false;
        }
    }

    public static boolean filterPermission(final String aPermission) {
        return false;
    }

    public static boolean isPositionTrackingSupported() {
        return true;
    }

    protected Intent getStoreIntent() {
        return null;
    }

    protected String getEyeTrackingPermissionString() {
        return null;
    }

    private static boolean sSxrLibrariesLoaded = false;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        // Load the QiYu/SXR native libraries BEFORE NativeActivity starts the OpenXR thread.
        // This is the same ordering ALVR uses. The Monado/VR700 runtime also wants libsxrapi.so;
        // if the runtime wins the race, the app-side SxrApi class is marked erroneous
        // ("Shared library ... already opened by ClassLoader ...") and sxrInitialize fails,
        // leaving a black screen. Loading the app copy first lets the runtime reuse/copy it,
        // and lets the app-side SxrApi.<clinit> (System.loadLibrary("sxrapi")) complete later.
        //
        // Load order matters: core/base first, qiyuapi last. System.loadLibrary is required so
        // JNI_OnLoad initializes the QVR globals before qiyu_Init.
        if (BuildConfig.QIYU_CONTROLLER_BRIDGE) {
            sSxrLibrariesLoaded = loadQiyuLibrary("qiyivrsdkcore");
            sSxrLibrariesLoaded &= loadQiyuLibrary("sxrapi");
            sSxrLibrariesLoaded &= loadQiyuLibrary("ashreader");
            sSxrLibrariesLoaded &= loadQiyuLibrary("qiyuapi");
        }

        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        setFullScreen();

        if (BuildConfig.QIYU_CONTROLLER_BRIDGE) {
            try {
                nativeSetSxrLibrariesLoaded(sSxrLibrariesLoaded);

                int deviceType = nativeGetQiyuDeviceType();
                boolean qiyuX = deviceType == DeviceType.QiyuX || DeviceType.isQiyuXModel();
                boolean qiyuDevice = deviceType != DeviceType.Unknown || qiyuX;
                // Enable the controller bridge for recognized QIYU devices (ALVR v20 OpenXR-path
                // behavior). The QIYU OpenXR runtime only exposes khr/simple_controller
                // (select+menu), so full controller pose/buttons must come from qiyuapi.
                // Generic OpenXR test devices such as XREAL must not call qiyu_Init: they do not
                // expose com.iqiyi.vr.provider, and the SDK turns that SecurityException into a
                // fatal CheckJNI abort on the next FindClass.
                nativeSetQiyuControllerBridgeEnabled(qiyuDevice);
                // Retain the Activity for the deferred qiyu_Init call. The bridge initializes
                // lazily from OpenXRInputSource once the OpenXR session is running; calling
                // qiyu_Init here would race the runtime's own SXR initialization.
                nativeSetQiyuActivity();

                Log.i(LOGTAG, "QIYU: deviceType=" + deviceType + (qiyuX ? " (Qiyu X)" : "") +
                        " -> QIYU controller bridge " + (qiyuDevice ? "enabled" : "disabled (not a Qiyu device)") +
                        " (deferred until OpenXR is ready), sxrLoaded=" + sSxrLibrariesLoaded);
            } catch (Throwable t) {
                Log.w(LOGTAG, "QIYU controller bridge init unavailable: " + t);
            }
        } else {
            Log.i(LOGTAG, "QIYU: OpenXR-only build; Qiyu SDK controller bridge not packaged");
        }

        // Debug-only hook: allows triggering the exact exit path via ADB
        //   adb shell am broadcast -a com.igalia.wolvic.DEBUG_EXIT
        // because the in-VR Quit button needs a controller ray that ADB cannot inject.
        if (BuildConfig.DEBUG) {
            IntentFilter filter = new IntentFilter("com.igalia.wolvic.DEBUG_EXIT");
            registerReceiver(mDebugExitReceiver, filter);
            Log.i(LOGTAG, "QIYU: debug exit receiver registered");
        }
    }

    private final BroadcastReceiver mDebugExitReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context aContext, Intent aIntent) {
            Log.i(LOGTAG, "QIYU: DEBUG_EXIT broadcast -> requestNativeExit (direct, bypasses dialog)");
            requestNativeExit();
        }
    };

    @Override
    public void onBackPressed() {
        Log.i(LOGTAG, "QIYU: exit requested; delegating to native OpenXR session exit");
        requestNativeExit();
    }

    // Core of the exit path. Both the real in-VR Quit button (via
    // VRBrowserActivity.super.onBackPressed() -> this method) and the debug
    // broadcast funnel here.
    //
    // Two Qiyu-firmware constraints shape this:
    //  1. Calling Activity.finish() (incl. via ANativeActivity_finish) while
    //     the runtime drives STOPPING -> IDLE blocks the main thread in
    //     activityPaused ~1min and trips system_server's Watchdog.
    //  2. Raw killProcess() while the session is still live leaves Monado's
    //     compositor holding the last frame -> the headset screen freezes.
    //
    // So: first ask the render thread to end the OpenXR session cleanly
    // (platformExit -> xrRequestExitSession -> STOPPING -> IDLE), let the
    // compositor release its frame, THEN terminate the process from Java.
    // The native loop deliberately does not post ANativeActivity_finish on
    // QIYU; this Java-side kill is the single teardown authority.
    private void requestNativeExit() {
        Log.i(LOGTAG, "QIYU: requestNativeExit: ending OpenXR session, then killing process");
        queueRunnable(this::platformExit);

        // Give the render thread a moment to process xrRequestExitSession and
        // walk the session down to IDLE so the swapchain/last frame is released
        // before the process goes away. This is the difference from the old
        // immediate-kill approach that froze the display.
        new Thread(() -> {
            try {
                Thread.sleep(900);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
            Log.i(LOGTAG, "QIYU: requestNativeExit: terminating process after clean session exit");
            android.os.Process.killProcess(android.os.Process.myPid());
        }, "qiyu-exit").start();
    }

    @Override
    protected void onDestroy() {
        if (BuildConfig.DEBUG) {
            try {
                unregisterReceiver(mDebugExitReceiver);
            } catch (IllegalArgumentException ignored) {
            }
        }
        super.onDestroy();
    }

    @Override
    protected void onPause() {
        Log.i(LOGTAG, "QIYU: PlatformActivity.onPause");
        super.onPause();
    }

    @Override
    protected void onStop() {
        Log.i(LOGTAG, "QIYU: PlatformActivity.onStop");
        super.onStop();
    }

    @Override
    protected void onResume() {
        setFullScreen();
        super.onResume();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            setFullScreen();
        }
    }

    protected void setFullScreen() {
        int flags = View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY;
        getWindow().getDecorView().setSystemUiVisibility(flags);
    }

    public final PlatformActivityPlugin createPlatformPlugin(WidgetManagerDelegate delegate) {
        return null;
    }

    protected native void queueRunnable(Runnable aRunnable);
    protected native boolean platformExit();
    private static native int nativeGetQiyuDeviceType();
    private static native void nativeSetQiyuControllerBridgeEnabled(boolean enabled);
    private static native void nativeSetSxrLibrariesLoaded(boolean loaded);
    private native void nativeSetQiyuActivity();
}
