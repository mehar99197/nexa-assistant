package org.nexa.phone;

import android.Manifest;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.os.Bundle;

import androidx.core.content.ContextCompat;

import org.qtproject.qt.android.bindings.QtActivity;

/**
 * Main Nexa Android Activity subclassing QtActivity:
 * handles LAUNCHER, ACTION_ASSIST, ACTION_VOICE_COMMAND, and wakeup/command extras from
 * NexaVoiceInteractionSession, NexaAssistTileService, and NexaWakeService across cold starts
 * and singleTop onNewIntent deliveries.
 */
public class NexaActivity extends QtActivity {
    public static final String EXTRA_ASSIST_WAKE = "nexa.assist_wake";
    public static final String EXTRA_VOICE_COMMAND = "nexa.voice_command";
    public static final String EXTRA_OPEN_MODE = "nexa.open_mode";
    public static final String EXTRA_FROM_BACKGROUND = "nexa.from_background";

    @Override
    public void onCreate(Bundle savedInstanceState) {
        NexaNativeBridge.setCurrentActivity(this);
        super.onCreate(savedInstanceState);
        restoreWakeServiceIfEnabled();
        handleIncomingIntent(getIntent(), false);
    }

    @Override
    protected void onResume() {
        super.onResume();
        NexaNativeBridge.setCurrentActivity(this);
        restoreWakeServiceIfEnabled();
        NexaNativeBridge.notifyAccessibilityState(NexaDeviceController.isAccessibilityEnabled(this));
        NexaNativeBridge.notifyWakeState(
                NexaWakeService.isRunning(), NexaWakeService.isPaused(), NexaWakeService.getStatusText());
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == NexaDeviceController.REQ_ASSISTANT_PERMS) {
            restoreWakeServiceIfEnabled();
            NexaNativeBridge.notifyWakeState(
                    NexaWakeService.isRunning(), NexaWakeService.isPaused(), NexaWakeService.getStatusText());
        }
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        if (intent != null) {
            setIntent(intent);
            handleIncomingIntent(intent, true);
        }
    }

    @Override
    protected void onDestroy() {
        if (NexaNativeBridge.getCurrentActivity() == this) {
            NexaNativeBridge.setCurrentActivity(null);
        }
        super.onDestroy();
    }

    private void restoreWakeServiceIfEnabled() {
        SharedPreferences prefs = getSharedPreferences(NexaDeviceController.PREFS_NAME, MODE_PRIVATE);
        if (prefs.getBoolean(NexaDeviceController.KEY_WAKE_ENABLED, false)
                && !NexaWakeService.isRunning()
                && ContextCompat.checkSelfPermission(this, Manifest.permission.RECORD_AUDIO)
                        == PackageManager.PERMISSION_GRANTED) {
            NexaWakeService.start(this);
        }
    }

    private void handleIncomingIntent(Intent intent, boolean fromOnNewIntent) {
        if (intent == null) return;
        // On cold start (onCreate), LaunchIntent::fromActivity() reads the Activity's getIntent()
        // directly once PhoneWindow starts; on singleTop onNewIntent we forward directly via JNI.
        if (!fromOnNewIntent) {
            return;
        }
        String voiceCmd = intent.getStringExtra(EXTRA_VOICE_COMMAND);
        boolean fromBg = intent.getBooleanExtra(EXTRA_FROM_BACKGROUND, false);
        if (voiceCmd != null && !voiceCmd.trim().isEmpty()) {
            NexaNativeBridge.dispatchVoiceCommand(this, voiceCmd.trim(), fromBg);
            return;
        }

        String action = intent.getAction();
        boolean assist = intent.getBooleanExtra(EXTRA_ASSIST_WAKE, false)
                || Intent.ACTION_ASSIST.equals(action)
                || Intent.ACTION_VOICE_COMMAND.equals(action);
        String openMode = intent.getStringExtra(EXTRA_OPEN_MODE);
        if (assist || (openMode != null && !openMode.trim().isEmpty())) {
            NexaNativeBridge.dispatchAssistWake(this, openMode == null ? "assistant" : openMode.trim(), true);
        }
    }
}
