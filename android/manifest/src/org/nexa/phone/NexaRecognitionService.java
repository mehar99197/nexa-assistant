package org.nexa.phone;

import android.content.Intent;
import android.os.RemoteException;
import android.speech.RecognitionService;
import android.speech.SpeechRecognizer;
import android.util.Log;

/**
 * RecognitionService required by Android's voice-interaction-service metadata contract so Nexa
 * qualifies as a full Default Digital Assistant across Android 9–16.
 */
public class NexaRecognitionService extends RecognitionService {
    private static final String TAG = "NexaRecognitionSvc";

    @Override
    protected void onStartListening(Intent recognizerIntent, Callback listener) {
        NexaNativeBridge.setAppContext(getApplicationContext());
        try {
            listener.error(SpeechRecognizer.ERROR_NO_MATCH);
        } catch (RemoteException e) {
            Log.w(TAG, "RecognitionService callback failed: " + e.getMessage());
        }
    }

    @Override
    protected void onCancel(Callback listener) {
        // No-op: Nexa performs speech recognition directly inside NexaWakeService / NexaAiLiveSession.
    }

    @Override
    protected void onStopListening(Callback listener) {
        // No-op.
    }
}
