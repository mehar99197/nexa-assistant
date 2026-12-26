package org.nexa.phone;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.os.SystemClock;
import android.util.Log;

import java.lang.ref.WeakReference;
import java.util.ArrayDeque;
import java.util.Deque;

/**
 * Central thread-safe JNI bridge between Android services/activities and C++ PhoneDeviceBridge.
 * Buffers wakeup/voice commands if a background service fires before Qt C++ finishes booting,
 * and flushes them as soon as C++ calls markNativeReady().
 */
public final class NexaNativeBridge {
    private static final String TAG = "NexaNativeBridge";
    private static final long PENDING_COMMAND_TTL_MS = 30_000L;

    private static final class PendingCommand {
        final String command;
        final boolean fromBackground;
        final long queuedAtMs;

        PendingCommand(String command, boolean fromBackground, long queuedAtMs) {
            this.command = command;
            this.fromBackground = fromBackground;
            this.queuedAtMs = queuedAtMs;
        }
    }

    private static final class PendingWake {
        final String mode;
        final boolean autoListen;

        PendingWake(String mode, boolean autoListen) {
            this.mode = mode;
            this.autoListen = autoListen;
        }
    }

    private static final Object LOCK = new Object();
    private static final Deque<PendingCommand> PENDING_COMMANDS = new ArrayDeque<>();
    private static final Deque<PendingWake> PENDING_WAKES = new ArrayDeque<>();
    private static volatile boolean sNativeReady = false;
    private static volatile Context sAppContext = null;
    private static volatile WeakReference<Activity> sActivityRef = new WeakReference<>(null);

    private NexaNativeBridge() {}

    // Native methods registered by C++ PhoneDeviceBridge::installNativeBridge().
    private static native void nativeOnVoiceCommand(String command, boolean fromBackground);
    private static native void nativeOnAssistWake(String mode, boolean autoListen);
    private static native void nativeOnWakeStateChanged(boolean running, boolean paused, String status);
    private static native void nativeOnAccessibilityStateChanged(boolean enabled);

    public static void setAppContext(Context context) {
        if (context != null) {
            sAppContext = context.getApplicationContext();
        }
    }

    public static Context getAppContext() {
        return sAppContext;
    }

    public static void setCurrentActivity(Activity activity) {
        if (activity != null) {
            sAppContext = activity.getApplicationContext();
            sActivityRef = new WeakReference<>(activity);
        } else {
            sActivityRef = new WeakReference<>(null);
        }
    }

    public static Activity getCurrentActivity() {
        Activity act = sActivityRef.get();
        if (act != null && act.isFinishing()) {
            return null;
        }
        return act;
    }

    public static boolean isNativeReady() {
        return sNativeReady;
    }

    public static void markNativeReady() {
        Deque<PendingCommand> cmds = new ArrayDeque<>();
        Deque<PendingWake> wakes = new ArrayDeque<>();
        synchronized (LOCK) {
            sNativeReady = true;
            while (!PENDING_COMMANDS.isEmpty()) {
                cmds.add(PENDING_COMMANDS.pollFirst());
            }
            while (!PENDING_WAKES.isEmpty()) {
                wakes.add(PENDING_WAKES.pollFirst());
            }
        }
        long now = SystemClock.elapsedRealtime();
        for (PendingWake w : wakes) {
            safeNativeAssistWake(w.mode, w.autoListen);
        }
        for (PendingCommand c : cmds) {
            if (now - c.queuedAtMs <= PENDING_COMMAND_TTL_MS) {
                safeNativeVoiceCommand(c.command, c.fromBackground);
            }
        }
    }

    public static void markNativeStopped() {
        synchronized (LOCK) {
            sNativeReady = false;
        }
    }

    /**
     * Dispatches a recognized voice command directly to C++ PhoneAssistantEngine if Qt C++ is
     * loaded (even while Nexa is in the background!), or boots NexaActivity carrying the command
     * if the process was cold-started by NexaWakeService / BootReceiver.
     */
    public static void dispatchVoiceCommand(Context context, String command, boolean fromBackground) {
        if (context != null) {
            setAppContext(context);
        }
        if (command == null || command.trim().isEmpty()) {
            return;
        }
        String cleaned = command.trim();
        boolean ready;
        synchronized (LOCK) {
            ready = sNativeReady;
        }
        if (ready) {
            safeNativeVoiceCommand(cleaned, fromBackground);
            return;
        }
        // Cold start path 1: if Nexa is the active VoiceInteractionService, launch via
        // VoiceInteractionSession.startAssistantActivity() which is BAL-exempt on Android 10–16.
        if (NexaVoiceInteractionService.isActiveService()
                && NexaVoiceInteractionService.triggerAssistWithCommand(cleaned, fromBackground)) {
            return;
        }
        // Cold start path 2: queue with TTL (avoiding silent loss if Android BAL drops startActivity)
        // and wake NexaActivity without EXTRA_VOICE_COMMAND so markNativeReady() runs it exactly once.
        synchronized (LOCK) {
            if (sNativeReady) {
                ready = true;
            } else {
                while (PENDING_COMMANDS.size() >= 8) {
                    PENDING_COMMANDS.pollFirst();
                }
                PENDING_COMMANDS.addLast(
                        new PendingCommand(cleaned, fromBackground, SystemClock.elapsedRealtime()));
            }
        }
        if (ready) {
            safeNativeVoiceCommand(cleaned, fromBackground);
            return;
        }
        if (sAppContext != null) {
            try {
                Intent intent = new Intent(sAppContext, NexaActivity.class);
                intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_SINGLE_TOP);
                sAppContext.startActivity(intent);
            } catch (Throwable t) {
                Log.w(TAG, "Could not cold-launch NexaActivity for command: " + t.getMessage());
            }
        }
    }

    public static void dispatchAssistWake(Context context, String mode, boolean autoListen) {
        if (context != null) {
            setAppContext(context);
        }
        String resolvedMode = mode == null ? "" : mode;
        boolean ready;
        synchronized (LOCK) {
            ready = sNativeReady;
            if (!ready) {
                PENDING_WAKES.clear();
                PENDING_WAKES.addLast(new PendingWake(resolvedMode, autoListen));
            }
        }
        if (ready) {
            safeNativeAssistWake(resolvedMode, autoListen);
        }
    }

    public static void notifyWakeState(boolean running, boolean paused, String status) {
        if (!sNativeReady) {
            return;
        }
        try {
            nativeOnWakeStateChanged(running, paused, status == null ? "" : status);
        } catch (UnsatisfiedLinkError ignored) {
            // Native library not loaded yet.
        }
    }

    public static void notifyAccessibilityState(boolean enabled) {
        if (!sNativeReady) {
            return;
        }
        try {
            nativeOnAccessibilityStateChanged(enabled);
        } catch (UnsatisfiedLinkError ignored) {
            // Native library not loaded yet.
        }
    }

    private static void safeNativeVoiceCommand(String command, boolean fromBackground) {
        try {
            nativeOnVoiceCommand(command, fromBackground);
        } catch (UnsatisfiedLinkError e) {
            Log.w(TAG, "Native bridge not linked for voice command: " + e.getMessage());
        }
    }

    private static void safeNativeAssistWake(String mode, boolean autoListen) {
        try {
            nativeOnAssistWake(mode, autoListen);
        } catch (UnsatisfiedLinkError e) {
            Log.w(TAG, "Native bridge not linked for assist wake: " + e.getMessage());
        }
    }
}
