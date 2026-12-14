package org.nexa.phone;

import android.service.voice.VoiceInteractionService;

/**
 * System Digital Assistant entry point (android.app.role.ASSISTANT).
 * Enables corner-swipe, Home-button hold, and Power-button hold to open
 * Nexa's floating VoiceInteractionSession overlay over any foreground app.
 */
public class NexaVoiceInteractionService extends VoiceInteractionService {
    @Override
    public void onReady() {
        super.onReady();
    }
}
