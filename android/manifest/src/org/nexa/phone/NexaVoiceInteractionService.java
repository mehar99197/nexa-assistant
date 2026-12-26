package org.nexa.phone;

import android.os.Bundle;
import android.service.voice.VoiceInteractionService;
import android.service.voice.VoiceInteractionSession;
import android.util.Log;

/**
 * Registers Nexa as an Android Default Digital Assistant (like Google Gemini) so users can select
 * Nexa in Android Settings -> Default Apps -> Digital Assistant App and summon it from anywhere
 * via long-press power / home / corner swipe.
 */
public class NexaVoiceInteractionService extends VoiceInteractionService {
    private static final String TAG = "NexaVoiceInteraction";
    private static volatile NexaVoiceInteractionService sInstance = null;

    @Override
    public void onReady() {
        super.onReady();
        sInstance = this;
        NexaNativeBridge.setAppContext(getApplicationContext());
        NexaNativeBridge.notifyAccessibilityState(NexaDeviceController.isAccessibilityEnabled(this));
        Log.i(TAG, "NexaVoiceInteractionService ready");
    }

    @Override
    public void onShutdown() {
        if (sInstance == this) {
            sInstance = null;
        }
        super.onShutdown();
    }

    public static boolean isActiveService() {
        return sInstance != null;
    }

    public static boolean triggerAssistSession() {
        return triggerAssistWithArgs(new Bundle());
    }

    public static boolean triggerAssistWithCommand(String voiceCommand, boolean fromBackground) {
        Bundle args = new Bundle();
        if (voiceCommand != null && !voiceCommand.trim().isEmpty()) {
            args.putString(NexaActivity.EXTRA_VOICE_COMMAND, voiceCommand.trim());
            args.putBoolean(NexaActivity.EXTRA_FROM_BACKGROUND, fromBackground);
        }
        return triggerAssistWithArgs(args);
    }

    private static boolean triggerAssistWithArgs(Bundle args) {
        NexaVoiceInteractionService svc = sInstance;
        if (svc == null) return false;
        try {
            svc.showSession(args, VoiceInteractionSession.SHOW_WITH_ASSIST);
            return true;
        } catch (Throwable t) {
            Log.w(TAG, "showSession failed: " + t.getMessage());
            return false;
        }
    }
}
