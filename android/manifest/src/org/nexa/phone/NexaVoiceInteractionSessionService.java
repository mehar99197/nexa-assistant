package org.nexa.phone;

import android.os.Bundle;
import android.service.voice.VoiceInteractionSession;
import android.service.voice.VoiceInteractionSessionService;

/**
 * Spawns NexaVoiceInteractionSession whenever Android summons Nexa as the active Digital Assistant.
 */
public class NexaVoiceInteractionSessionService extends VoiceInteractionSessionService {
    @Override
    public VoiceInteractionSession onNewSession(Bundle args) {
        NexaNativeBridge.setAppContext(getApplicationContext());
        return new NexaVoiceInteractionSession(this);
    }
}
