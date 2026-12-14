package org.nexa.phone;

import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.speech.RecognitionListener;
import android.speech.RecognitionService;
import android.speech.SpeechRecognizer;

/**
 * RecognitionService required by VoiceInteractionServiceInfo. Delegates directly to an external
 * system SpeechRecognizer (e.g. Google Speech Services) so Nexa never loops back into itself.
 */
public class NexaRecognitionService extends RecognitionService {
    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private SpeechRecognizer delegate;

    @Override
    protected void onStartListening(Intent recognizerIntent, Callback listener) {
        mainHandler.post(() -> {
            try {
                if (delegate != null) {
                    delegate.destroy();
                    delegate = null;
                }
                delegate = NexaAndroidBridge.createSystemSpeechRecognizer(this);
                if (delegate == null) {
                    safeError(listener, SpeechRecognizer.ERROR_CLIENT);
                    return;
                }
                delegate.setRecognitionListener(new RecognitionListener() {
                    @Override public void onReadyForSpeech(Bundle params) {
                        try { listener.readyForSpeech(params != null ? params : new Bundle()); } catch (Throwable ignored) {}
                    }
                    @Override public void onBeginningOfSpeech() {
                        try { listener.beginningOfSpeech(); } catch (Throwable ignored) {}
                    }
                    @Override public void onRmsChanged(float rmsdB) {
                        try { listener.rmsChanged(rmsdB); } catch (Throwable ignored) {}
                    }
                    @Override public void onBufferReceived(byte[] buffer) {
                        try { listener.bufferReceived(buffer); } catch (Throwable ignored) {}
                    }
                    @Override public void onEndOfSpeech() {
                        try { listener.endOfSpeech(); } catch (Throwable ignored) {}
                    }
                    @Override public void onError(int error) {
                        safeError(listener, error);
                    }
                    @Override public void onResults(Bundle results) {
                        try { listener.results(results != null ? results : new Bundle()); } catch (Throwable ignored) {}
                    }
                    @Override public void onPartialResults(Bundle partialResults) {
                        try { listener.partialResults(partialResults != null ? partialResults : new Bundle()); } catch (Throwable ignored) {}
                    }
                    @Override public void onEvent(int eventType, Bundle params) {}
                });
                delegate.startListening(recognizerIntent);
            } catch (Throwable t) {
                safeError(listener, SpeechRecognizer.ERROR_CLIENT);
            }
        });
    }

    @Override
    protected void onCancel(Callback listener) {
        mainHandler.post(() -> {
            if (delegate != null) {
                try { delegate.cancel(); } catch (Throwable ignored) {}
            }
        });
    }

    @Override
    protected void onStopListening(Callback listener) {
        mainHandler.post(() -> {
            if (delegate != null) {
                try { delegate.stopListening(); } catch (Throwable ignored) {}
            }
        });
    }

    @Override
    public void onDestroy() {
        mainHandler.post(() -> {
            if (delegate != null) {
                try { delegate.destroy(); } catch (Throwable ignored) {}
                delegate = null;
            }
        });
        super.onDestroy();
    }

    private static void safeError(Callback listener, int code) {
        try { listener.error(code); } catch (Throwable ignored) {}
    }
}
