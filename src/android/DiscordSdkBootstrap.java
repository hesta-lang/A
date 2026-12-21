package com.hesta.discordrpc;

import android.app.Activity;
import android.app.Application;
import android.os.Bundle;
import android.util.Log;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;

import com.discord.socialsdk.DiscordSocialSdkInit;

import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;

/**
 * Runtime bootstrap for Geode. This class is loaded from the mod's private DEX;
 * it is not added to or merged into the Geometry Dash APK.
 */
public final class DiscordSdkBootstrap {
    private static final String TAG = "GeodeDiscordRPC";
    private static volatile boolean initialized;
    private static volatile boolean lifecycleCallbacksRegistered;

    private static native void nativeOnActivityStopped();
    private static native void nativeOnActivityResumed();
    private static native void nativeOnActivityDestroyed();

    private DiscordSdkBootstrap() {}

    private static void registerLifecycleCallbacks(Activity activity) {
        if (lifecycleCallbacksRegistered) return;
        final Application application = activity.getApplication();
        application.registerActivityLifecycleCallbacks(new Application.ActivityLifecycleCallbacks() {
            @Override public void onActivityCreated(Activity a, Bundle state) {}
            @Override public void onActivityStarted(Activity a) {}
            @Override public void onActivityResumed(Activity a) {
                if (a == activity) nativeOnActivityResumed();
            }
            @Override public void onActivityPaused(Activity a) {}
            @Override public void onActivityStopped(Activity a) {
                if (a == activity) nativeOnActivityStopped();
            }
            @Override public void onActivitySaveInstanceState(Activity a, Bundle state) {}
            @Override public void onActivityDestroyed(Activity a) {
                // Do not clear when Android merely backgrounds or recreates the
                // Activity. isFinishing() distinguishes a real user exit.
                if (a == activity && a.isFinishing()) nativeOnActivityDestroyed();
            }
        });
        lifecycleCallbacksRegistered = true;
        Log.i(TAG, "[DRPC-DIAG] Android activity lifecycle callbacks registered");
    }



    public static void initialize(final Activity activity) {
        if (activity == null) {
            throw new IllegalArgumentException("Geometry Dash Activity is null");
        }
        registerLifecycleCallbacks(activity);
        if (initialized) {
            Log.i(TAG, "[DRPC-DIAG] Java SDK bootstrap already completed");
            return;
        }

        try {
            PackageInfo discord = activity.getPackageManager().getPackageInfo("com.discord", 0);
            Log.i(TAG, "[DRPC-DIAG] discord_app=installed package=com.discord version=" + discord.versionName);
        } catch (PackageManager.NameNotFoundException missing) {
            Log.e(TAG, "[DRPC-DIAG] discord_app=not_found package=com.discord");
        } catch (Throwable queryFailure) {
            Log.e(TAG, "[DRPC-DIAG] discord_app=check_failed", queryFailure);
        }

        Log.i(TAG, "[DRPC-DIAG] android_sdk=" + android.os.Build.VERSION.SDK_INT
            + " activity=" + activity.getClass().getName());

        final CountDownLatch finished = new CountDownLatch(1);
        final AtomicReference<Throwable> failure = new AtomicReference<>();

        Runnable task = new Runnable() {
            @Override
            public void run() {
                try {
                    Log.i(TAG, "[DRPC-DIAG] stage=java.set_engine_activity.begin");
                    DiscordSocialSdkInit.setEngineActivity(activity);
                    initialized = true;
                    Log.i(TAG, "[DRPC-DIAG] stage=java.set_engine_activity.success");
                } catch (Throwable error) {
                    failure.set(error);
                    Log.e(TAG, "[DRPC-DIAG] stage=java.set_engine_activity.failed", error);
                } finally {
                    finished.countDown();
                }
            }
        };

        // The SDK initializer creates Android context state and must run on the
        // Activity's UI thread. runOnUiThread executes inline when already there.
        activity.runOnUiThread(task);

        try {
            if (!finished.await(10, TimeUnit.SECONDS)) {
                throw new IllegalStateException("Timed out waiting for Discord SDK initialization on the Android UI thread");
            }
        } catch (InterruptedException interrupted) {
            Thread.currentThread().interrupt();
            throw new IllegalStateException("Interrupted while initializing Discord Social SDK", interrupted);
        }

        Throwable error = failure.get();
        if (error != null) {
            throw new IllegalStateException("DiscordSocialSdkInit.setEngineActivity failed", error);
        }
    }
}
