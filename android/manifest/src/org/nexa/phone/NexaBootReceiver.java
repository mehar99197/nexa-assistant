package org.nexa.phone;

import android.Manifest;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.util.Log;

import androidx.core.content.ContextCompat;

/**
 * Restarts Nexa's always-on background "Hey Nexa" foreground service after device boot or app
 * update when the user has enabled both Always-On Wake and Auto-start on boot.
 */
public class NexaBootReceiver extends BroadcastReceiver {
    private static final String TAG = "NexaBootReceiver";

    @Override
    public void onReceive(Context context, Intent intent) {
        if (context == null || intent == null) return;
        String action = intent.getAction();
        if (!Intent.ACTION_BOOT_COMPLETED.equals(action)
                && !Intent.ACTION_MY_PACKAGE_REPLACED.equals(action)) {
            return;
        }
        NexaNativeBridge.setAppContext(context);
        SharedPreferences prefs = context.getSharedPreferences(
                NexaDeviceController.PREFS_NAME, Context.MODE_PRIVATE);
        boolean wakeEnabled = prefs.getBoolean(NexaDeviceController.KEY_WAKE_ENABLED, false);
        boolean autoStart = prefs.getBoolean(NexaDeviceController.KEY_AUTO_START_BOOT, false);
        if (!wakeEnabled || !autoStart) {
            return;
        }
        if (ContextCompat.checkSelfPermission(context, Manifest.permission.RECORD_AUDIO)
                != PackageManager.PERMISSION_GRANTED) {
            Log.w(TAG, "Skipping boot start: RECORD_AUDIO not granted");
            return;
        }
        try {
            NexaWakeService.start(context);
        } catch (Throwable t) {
            Log.w(TAG, "Boot start deferred by Android background restrictions: " + t.getMessage());
        }
    }
}
