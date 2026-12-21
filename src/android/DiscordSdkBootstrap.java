package com.hesta.discordrpc;

import android.app.Activity;
import android.util.Log;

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

    private DiscordSdkBootstrap() {}

    public static void initialize(final Activity activity) {
        if (activity == null) {
            throw new IllegalArgumentException("Geometry Dash Activity is null");
        }
        if (initialized) {
            Log.i(TAG, "[DRPC-DIAG] Java SDK bootstrap already completed");
            return;
        }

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
