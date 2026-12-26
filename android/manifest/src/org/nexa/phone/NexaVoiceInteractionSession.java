package org.nexa.phone;

import android.content.Context;
import android.content.Intent;
import android.os.Bundle;
import android.service.voice.VoiceInteractionSession;
import android.util.Log;

/**
 * System Digital Assistant session summoned over any app (long-press power / home / corner swipe).
 * Hands off directly to NexaActivity in Phone Assistant / Live listening mode and closes the empty
 * system overlay cleanly.
 */
public class NexaVoiceInteractionSession extends VoiceInteractionSession {
    private static final String TAG = "NexaVoiceSession";

    public NexaVoiceInteractionSession(Context context) {
        super(context);
    }

    @Override
    public void onShow(Bundle args, int showFlags) {
        super.onShow(args, showFlags);
        Context context = getContext();
        NexaNativeBridge.setAppContext(context);

        Intent intent = new Intent(context, NexaActivity.class);
        intent.setAction(Intent.ACTION_ASSIST);
        intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_SINGLE_TOP);
        String voiceCmd = args != null ? args.getString(NexaActivity.EXTRA_VOICE_COMMAND) : null;
        if (voiceCmd != null && !voiceCmd.trim().isEmpty()) {
            intent.putExtra(NexaActivity.EXTRA_VOICE_COMMAND, voiceCmd.trim());
            intent.putExtra(NexaActivity.EXTRA_FROM_BACKGROUND,
                    args.getBoolean(NexaActivity.EXTRA_FROM_BACKGROUND, false));
        } else {
            intent.putExtra(NexaActivity.EXTRA_ASSIST_WAKE, true);
            intent.putExtra(NexaActivity.EXTRA_OPEN_MODE, "assistant");
        }

        try {
            startAssistantActivity(intent);
        } catch (Throwable primaryErr) {
            try {
                context.startActivity(intent);
            } catch (Throwable fallbackErr) {
                Log.w(TAG, "Failed to launch NexaActivity from assistant session: " + fallbackErr.getMessage());
            }
        }
        finish();
    }
}
