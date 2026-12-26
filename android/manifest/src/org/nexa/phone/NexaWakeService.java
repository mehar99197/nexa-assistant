package org.nexa.phone;

import android.Manifest;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.content.pm.ServiceInfo;
import android.media.AudioManager;
import android.media.ToneGenerator;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.PowerManager;
import android.speech.RecognitionListener;
import android.speech.RecognitionService;
import android.speech.RecognizerIntent;
import android.speech.SpeechRecognizer;
import android.util.Log;

import androidx.core.app.NotificationCompat;
import androidx.core.content.ContextCompat;

import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/**
 * Always-running Android Foreground Service (foregroundServiceType="microphone", START_STICKY)
 * providing continuous background "Hey Nexa" wake-word listening:
 * - Supports one-breath commands ("Hey Nexa open YouTube") and two-step wake ("Hey Nexa" -> chime -> command).
 * - Persistent silent notification with Listen Now / Pause / Stop controls.
 * - Acquires a bounded PARTIAL_WAKE_LOCK during active command handoff.
 * - Automatically pauses its SpeechRecognizer whenever foreground Recorder / PhoneLiveController
 *   or Android TTS is active so there is zero microphone contention or self-triggering.
 */
public class NexaWakeService extends Service {
    private static final String TAG = "NexaWakeService";
    private static final String CHANNEL_ID = "nexa_assistant_wake";
    private static final int NOTIFICATION_ID = 2001;

    public static final String ACTION_START = "org.nexa.phone.action.WAKE_START";
    public static final String ACTION_LISTEN_NOW = "org.nexa.phone.action.WAKE_LISTEN_NOW";
    public static final String ACTION_TOGGLE_PAUSE = "org.nexa.phone.action.WAKE_TOGGLE_PAUSE";
    public static final String ACTION_STOP = "org.nexa.phone.action.WAKE_STOP";

    private static final long COMMAND_LISTEN_WINDOW_MS = 8500L;
    private static final long WAKE_LOCK_TIMEOUT_MS = 45_000L;
    private static final long BASE_RETRY_DELAY_MS = 350L;
    private static final long MAX_RETRY_DELAY_MS = 5000L;

    private static volatile NexaWakeService sInstance = null;
    private static volatile boolean sRunning = false;
    private static volatile boolean sPaused = false;
    private static volatile boolean sForegroundMicBusy = false;
    private static volatile boolean sNativeTtsSpeaking = false;
    private static volatile boolean sExternalTtsSpeaking = false;
    private static volatile String sStatusText = "Background \"Hey Nexa\" listening is off.";

    private Handler mainHandler;
    private SpeechRecognizer recognizer;
    private PowerManager.WakeLock commandWakeLock;
    private boolean useOnDeviceRecognizer = true;
    private boolean awaitingCommand = false;
    private boolean recognizerListening = false;
    private boolean partialWakeHandled = false;
    private long retryDelayMs = BASE_RETRY_DELAY_MS;

    private final Runnable restartRunnable = this::startListeningIfAllowed;
    private final Runnable commandTimeoutRunnable = () -> {
        if (awaitingCommand) {
            awaitingCommand = false;
            releaseCommandWakeLock();
            updateStatus("Listening for \"Hey Nexa\"");
            scheduleRestart(350L);
        }
    };

    public static boolean isRunning() {
        return sRunning;
    }

    public static boolean isPaused() {
        return sPaused;
    }

    public static String getStatusText() {
        return sStatusText;
    }

    public static boolean start(Context context) {
        if (context == null) return false;
        Context app = context.getApplicationContext();
        NexaNativeBridge.setAppContext(app);
        if (ContextCompat.checkSelfPermission(app, Manifest.permission.RECORD_AUDIO)
                != PackageManager.PERMISSION_GRANTED) {
            sStatusText = "Microphone permission required for background \"Hey Nexa\".";
            NexaNativeBridge.notifyWakeState(false, false, sStatusText);
            return false;
        }
        try {
            Intent intent = new Intent(app, NexaWakeService.class);
            intent.setAction(ACTION_START);
            ContextCompat.startForegroundService(app, intent);
            return true;
        } catch (Throwable t) {
            Log.w(TAG, "Failed to start NexaWakeService: " + t.getMessage());
            sStatusText = "Could not start background service: " + t.getMessage();
            NexaNativeBridge.notifyWakeState(false, false, sStatusText);
            return false;
        }
    }

    public static void stop(Context context) {
        if (context == null) return;
        try {
            Intent intent = new Intent(context.getApplicationContext(), NexaWakeService.class);
            intent.setAction(ACTION_STOP);
            context.getApplicationContext().stopService(intent);
        } catch (Throwable t) {
            Log.w(TAG, "Failed to stop NexaWakeService: " + t.getMessage());
        }
        sRunning = false;
        sPaused = false;
        sStatusText = "Background \"Hey Nexa\" listening is off.";
        NexaNativeBridge.notifyWakeState(false, false, sStatusText);
    }

    private static boolean isAnyTtsSpeaking() {
        return sNativeTtsSpeaking || sExternalTtsSpeaking;
    }

    public static void setForegroundMicBusy(boolean busy) {
        sForegroundMicBusy = busy;
        NexaWakeService svc = sInstance;
        if (svc == null || svc.mainHandler == null) return;
        if (busy && Looper.myLooper() != Looper.getMainLooper()) {
            // Synchronously release SpeechRecognizer on Android's main Looper before foreground
            // Recorder / PhoneLiveController opens QAudioSource so there is zero mic contention.
            CountDownLatch latch = new CountDownLatch(1);
            svc.mainHandler.post(() -> {
                try {
                    svc.onMicContentionChanged();
                } finally {
                    latch.countDown();
                }
            });
            try {
                latch.await(400L, TimeUnit.MILLISECONDS);
            } catch (InterruptedException ignored) {
                Thread.currentThread().interrupt();
            }
        } else {
            svc.mainHandler.post(svc::onMicContentionChanged);
        }
    }

    public static void setTtsSpeaking(boolean speaking) {
        sNativeTtsSpeaking = speaking;
        NexaWakeService svc = sInstance;
        if (svc != null && svc.mainHandler != null) {
            svc.mainHandler.post(svc::onMicContentionChanged);
        }
    }

    public static void setExternalTtsSpeaking(boolean speaking) {
        sExternalTtsSpeaking = speaking;
        NexaWakeService svc = sInstance;
        if (svc != null && svc.mainHandler != null) {
            svc.mainHandler.post(svc::onMicContentionChanged);
        }
    }

    @Override
    public void onCreate() {
        super.onCreate();
        sInstance = this;
        NexaNativeBridge.setAppContext(getApplicationContext());
        mainHandler = new Handler(Looper.getMainLooper());
        ensureNotificationChannel();
        PowerManager pm = (PowerManager) getSystemService(Context.POWER_SERVICE);
        if (pm != null) {
            commandWakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "NexaPhone:WakeCommand");
            commandWakeLock.setReferenceCounted(false);
        }
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        String action = intent != null ? intent.getAction() : ACTION_START;
        if (ACTION_STOP.equals(action)) {
            SharedPreferences prefs = getSharedPreferences(NexaDeviceController.PREFS_NAME, MODE_PRIVATE);
            prefs.edit().putBoolean(NexaDeviceController.KEY_WAKE_ENABLED, false).apply();
            teardownRecognizer();
            sRunning = false;
            sPaused = false;
            sStatusText = "Background \"Hey Nexa\" listening is off.";
            NexaNativeBridge.notifyWakeState(false, false, sStatusText);
            stopForeground(STOP_FOREGROUND_REMOVE);
            stopSelf();
            return START_NOT_STICKY;
        }

        if (ContextCompat.checkSelfPermission(this, Manifest.permission.RECORD_AUDIO)
                != PackageManager.PERMISSION_GRANTED) {
            sRunning = false;
            sStatusText = "Grant Microphone permission to enable \"Hey Nexa\".";
            NexaNativeBridge.notifyWakeState(false, false, sStatusText);
            stopSelf();
            return START_NOT_STICKY;
        }

        try {
            Notification notif = buildNotification(sPaused ? "Paused" : "Listening for \"Hey Nexa\"");
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                startForeground(NOTIFICATION_ID, notif, ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE);
            } else {
                startForeground(NOTIFICATION_ID, notif);
            }
        } catch (Throwable t) {
            Log.e(TAG, "startForeground(microphone) failed: " + t.getMessage());
            sRunning = false;
            sStatusText = "Could not start foreground mic service: " + t.getMessage();
            NexaNativeBridge.notifyWakeState(false, false, sStatusText);
            stopSelf();
            return START_NOT_STICKY;
        }

        sRunning = true;
        if (ACTION_TOGGLE_PAUSE.equals(action)) {
            sPaused = !sPaused;
            if (sPaused) {
                awaitingCommand = false;
                teardownRecognizer();
                updateStatus("Paused — tap Resume to listen");
            } else {
                retryDelayMs = BASE_RETRY_DELAY_MS;
                updateStatus("Listening for \"Hey Nexa\"");
                scheduleRestart(200L);
            }
            return START_STICKY;
        }

        if (ACTION_LISTEN_NOW.equals(action)) {
            sPaused = false;
            armCommandListening();
            return START_STICKY;
        }

        // ACTION_START or OS sticky restart.
        if (!sPaused) {
            updateStatus("Listening for \"Hey Nexa\"");
            scheduleRestart(250L);
        } else {
            updateStatus("Paused — tap Resume to listen");
        }
        return START_STICKY;
    }

    @Override
    public void onDestroy() {
        if (sInstance == this) {
            sInstance = null;
        }
        sRunning = false;
        if (mainHandler != null) {
            mainHandler.removeCallbacks(restartRunnable);
            mainHandler.removeCallbacks(commandTimeoutRunnable);
        }
        teardownRecognizer();
        releaseCommandWakeLock();
        NexaNativeBridge.notifyWakeState(false, false, "Background \"Hey Nexa\" listening is off.");
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    private void onMicContentionChanged() {
        if (!sRunning) return;
        if (sForegroundMicBusy || isAnyTtsSpeaking()) {
            mainHandler.removeCallbacks(restartRunnable);
            mainHandler.removeCallbacks(commandTimeoutRunnable);
            awaitingCommand = false;
            teardownRecognizer();
            if (sForegroundMicBusy) {
                updateStatus("Yielded mic to active Nexa Live");
            }
        } else if (!sPaused) {
            retryDelayMs = BASE_RETRY_DELAY_MS;
            updateStatus("Listening for \"Hey Nexa\"");
            scheduleRestart(350L);
        }
    }

    private void armCommandListening() {
        acquireCommandWakeLock();
        playWakeChime();
        awaitingCommand = true;
        partialWakeHandled = false;
        mainHandler.removeCallbacks(commandTimeoutRunnable);
        mainHandler.postDelayed(commandTimeoutRunnable, COMMAND_LISTEN_WINDOW_MS);
        updateStatus("Listening for your command…");
        teardownRecognizer();
        scheduleRestart(180L);
    }

    private void scheduleRestart(long delayMs) {
        if (mainHandler == null) return;
        mainHandler.removeCallbacks(restartRunnable);
        mainHandler.postDelayed(restartRunnable, Math.max(100L, delayMs));
    }

    private void startListeningIfAllowed() {
        if (!sRunning || sPaused || sForegroundMicBusy || isAnyTtsSpeaking()) {
            return;
        }
        if (ContextCompat.checkSelfPermission(this, Manifest.permission.RECORD_AUDIO)
                != PackageManager.PERMISSION_GRANTED) {
            updateStatus("Microphone permission missing");
            return;
        }
        if (recognizerListening) {
            return;
        }
        try {
            if (recognizer == null) {
                recognizer = createBestRecognizer();
                if (recognizer == null) {
                    updateStatus("Android SpeechRecognizer unavailable on this device");
                    return;
                }
                recognizer.setRecognitionListener(createListener());
            }
            Intent recIntent = new Intent(RecognizerIntent.ACTION_RECOGNIZE_SPEECH);
            recIntent.putExtra(RecognizerIntent.EXTRA_LANGUAGE_MODEL, RecognizerIntent.LANGUAGE_MODEL_FREE_FORM);
            recIntent.putExtra(RecognizerIntent.EXTRA_PARTIAL_RESULTS, true);
            recIntent.putExtra(RecognizerIntent.EXTRA_MAX_RESULTS, 3);
            recIntent.putExtra(RecognizerIntent.EXTRA_CALLING_PACKAGE, getPackageName());
            recIntent.putExtra(RecognizerIntent.EXTRA_SPEECH_INPUT_COMPLETE_SILENCE_LENGTH_MILLIS, 1500L);
            recIntent.putExtra(RecognizerIntent.EXTRA_SPEECH_INPUT_POSSIBLY_COMPLETE_SILENCE_LENGTH_MILLIS, 1200L);
            partialWakeHandled = false;
            recognizerListening = true;
            recognizer.startListening(recIntent);
        } catch (Throwable t) {
            Log.w(TAG, "SpeechRecognizer.startListening failed: " + t.getMessage());
            teardownRecognizer();
            backoffAndRestart();
        }
    }

    private SpeechRecognizer createBestRecognizer() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S && useOnDeviceRecognizer) {
            try {
                if (SpeechRecognizer.isOnDeviceRecognitionAvailable(this)) {
                    return SpeechRecognizer.createOnDeviceSpeechRecognizer(this);
                }
            } catch (Throwable t) {
                Log.w(TAG, "On-device SpeechRecognizer unavailable, falling back: " + t.getMessage());
                useOnDeviceRecognizer = false;
            }
        }
        // When Nexa is selected as the Android Default Digital Assistant, the system default
        // RecognitionService may point to NexaRecognitionService itself. Always resolve an external
        // RecognitionService component so we never bind recursively to ourselves.
        ComponentName external = findExternalRecognitionService();
        if (external != null) {
            try {
                return SpeechRecognizer.createSpeechRecognizer(this, external);
            } catch (Throwable t) {
                Log.w(TAG, "Explicit SpeechRecognizer (" + external.flattenToShortString() + ") failed: " + t.getMessage());
            }
        }
        if (SpeechRecognizer.isRecognitionAvailable(this)) {
            return SpeechRecognizer.createSpeechRecognizer(this);
        }
        return null;
    }

    private ComponentName findExternalRecognitionService() {
        try {
            PackageManager pm = getPackageManager();
            List<ResolveInfo> services = pm.queryIntentServices(
                    new Intent(RecognitionService.SERVICE_INTERFACE), 0);
            if (services == null || services.isEmpty()) return null;
            String selfPkg = getPackageName();
            String[] preferredPkgs = new String[]{
                    "com.google.android.tts",
                    "com.google.android.as",
                    "com.google.android.googlequicksearchbox",
                    "com.samsung.android.bixby.agent",
            };
            for (String pref : preferredPkgs) {
                for (ResolveInfo ri : services) {
                    if (ri.serviceInfo != null && pref.equals(ri.serviceInfo.packageName)) {
                        return new ComponentName(ri.serviceInfo.packageName, ri.serviceInfo.name);
                    }
                }
            }
            for (ResolveInfo ri : services) {
                if (ri.serviceInfo != null && !selfPkg.equals(ri.serviceInfo.packageName)) {
                    return new ComponentName(ri.serviceInfo.packageName, ri.serviceInfo.name);
                }
            }
        } catch (Throwable t) {
            Log.w(TAG, "Could not enumerate external RecognitionService: " + t.getMessage());
        }
        return null;
    }

    private RecognitionListener createListener() {
        return new RecognitionListener() {
            @Override
            public void onReadyForSpeech(Bundle params) {
                retryDelayMs = BASE_RETRY_DELAY_MS;
            }

            @Override
            public void onBeginningOfSpeech() {}

            @Override
            public void onRmsChanged(float rmsdB) {}

            @Override
            public void onBufferReceived(byte[] buffer) {}

            @Override
            public void onEndOfSpeech() {}

            @Override
            public void onError(int error) {
                recognizerListening = false;
                if (error == SpeechRecognizer.ERROR_INSUFFICIENT_PERMISSIONS) {
                    updateStatus("Microphone permission needed");
                    teardownRecognizer();
                    return;
                }
                // On Android 12+, if on-device model isn't downloaded, fall back to standard SpeechRecognizer.
                if (useOnDeviceRecognizer && (error == SpeechRecognizer.ERROR_LANGUAGE_NOT_SUPPORTED
                        || error == SpeechRecognizer.ERROR_LANGUAGE_UNAVAILABLE
                        || error == SpeechRecognizer.ERROR_SERVER
                        || error == SpeechRecognizer.ERROR_CLIENT)) {
                    useOnDeviceRecognizer = false;
                    teardownRecognizer();
                } else if (error == SpeechRecognizer.ERROR_RECOGNIZER_BUSY
                        || error == SpeechRecognizer.ERROR_AUDIO) {
                    teardownRecognizer();
                }

                if (awaitingCommand) {
                    awaitingCommand = false;
                    mainHandler.removeCallbacks(commandTimeoutRunnable);
                    releaseCommandWakeLock();
                    updateStatus("Listening for \"Hey Nexa\"");
                }

                if (error == SpeechRecognizer.ERROR_NO_MATCH || error == SpeechRecognizer.ERROR_SPEECH_TIMEOUT) {
                    retryDelayMs = BASE_RETRY_DELAY_MS;
                    scheduleRestart(300L);
                } else {
                    backoffAndRestart();
                }
            }

            @Override
            public void onResults(Bundle results) {
                recognizerListening = false;
                retryDelayMs = BASE_RETRY_DELAY_MS;
                ArrayList<String> matches = results != null
                        ? results.getStringArrayList(SpeechRecognizer.RESULTS_RECOGNITION) : null;
                handleSpokenCandidates(matches, false);
            }

            @Override
            public void onPartialResults(Bundle partialResults) {
                if (awaitingCommand || partialWakeHandled) return;
                ArrayList<String> matches = partialResults != null
                        ? partialResults.getStringArrayList(SpeechRecognizer.RESULTS_RECOGNITION) : null;
                if (matches == null || matches.isEmpty()) return;
                // Only inspect partial results to note wake-word presence; wait for final results for command body.
                for (String cand : matches) {
                    NexaWakeParser.Result parsed = NexaWakeParser.parse(cand);
                    if (parsed.matched) {
                        partialWakeHandled = true;
                        acquireCommandWakeLock();
                        updateStatus("Heard \"Hey Nexa\"…");
                        break;
                    }
                }
            }

            @Override
            public void onEvent(int eventType, Bundle params) {}
        };
    }

    private void handleSpokenCandidates(ArrayList<String> candidates, boolean isPartial) {
        if (isPartial) return;
        if (awaitingCommand) {
            awaitingCommand = false;
            mainHandler.removeCallbacks(commandTimeoutRunnable);
            String bestCmd = "";
            if (candidates != null && !candidates.isEmpty()) {
                bestCmd = candidates.get(0) == null ? "" : candidates.get(0).trim();
                // Strip duplicate wake word if the user said "Hey Nexa" again; if they ONLY repeated
                // bare "Hey Nexa", re-arm the command window rather than dropping it.
                NexaWakeParser.Result stripped = NexaWakeParser.parse(bestCmd);
                if (stripped.matched) {
                    if (stripped.hasCommand) {
                        bestCmd = stripped.command;
                    } else {
                        armCommandListening();
                        return;
                    }
                }
            }
            if (!bestCmd.isEmpty()) {
                dispatchCommand(bestCmd);
            } else {
                releaseCommandWakeLock();
                updateStatus("Listening for \"Hey Nexa\"");
                scheduleRestart(350L);
            }
            return;
        }

        if (candidates != null) {
            for (String cand : candidates) {
                NexaWakeParser.Result parsed = NexaWakeParser.parse(cand);
                if (parsed.matched) {
                    if (parsed.hasCommand) {
                        // One-breath command: "Hey Nexa open YouTube"
                        acquireCommandWakeLock();
                        playWakeChime();
                        dispatchCommand(parsed.command);
                        return;
                    } else {
                        // Two-step wake: "Hey Nexa" -> chime -> listen for follow-up command
                        armCommandListening();
                        return;
                    }
                }
            }
        }

        releaseCommandWakeLock();
        updateStatus("Listening for \"Hey Nexa\"");
        scheduleRestart(300L);
    }

    private void dispatchCommand(String command) {
        Log.i(TAG, "Dispatching background voice command: " + command);
        updateStatus("Running: " + command);
        NexaNativeBridge.dispatchVoiceCommand(getApplicationContext(), command, true);
        // Release command wake lock after a short grace window while C++ executes.
        mainHandler.postDelayed(() -> {
            releaseCommandWakeLock();
            if (sRunning && !sPaused && !sForegroundMicBusy && !isAnyTtsSpeaking()) {
                updateStatus("Listening for \"Hey Nexa\"");
                scheduleRestart(800L);
            }
        }, 1200L);
    }

    private void backoffAndRestart() {
        long delay = retryDelayMs;
        retryDelayMs = Math.min(MAX_RETRY_DELAY_MS, retryDelayMs * 2L);
        scheduleRestart(delay);
    }

    private void teardownRecognizer() {
        recognizerListening = false;
        if (recognizer != null) {
            try {
                recognizer.cancel();
                recognizer.destroy();
            } catch (Throwable ignored) {
                // Best-effort cleanup.
            }
            recognizer = null;
        }
    }

    private void acquireCommandWakeLock() {
        try {
            if (commandWakeLock != null && !commandWakeLock.isHeld()) {
                commandWakeLock.acquire(WAKE_LOCK_TIMEOUT_MS);
            }
        } catch (Throwable ignored) {
            // Wake lock is best-effort.
        }
    }

    private void releaseCommandWakeLock() {
        try {
            if (commandWakeLock != null && commandWakeLock.isHeld()) {
                commandWakeLock.release();
            }
        } catch (Throwable ignored) {
            // Ignore double release.
        }
    }

    private void playWakeChime() {
        try {
            ToneGenerator tg = new ToneGenerator(AudioManager.STREAM_NOTIFICATION, 70);
            tg.startTone(ToneGenerator.TONE_PROP_BEEP, 130);
            mainHandler.postDelayed(tg::release, 250L);
        } catch (Throwable ignored) {
            // Device may be muted or audio busy.
        }
    }

    private void updateStatus(String text) {
        sStatusText = text;
        NexaNativeBridge.notifyWakeState(sRunning, sPaused, text);
        try {
            NotificationManager nm = (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
            if (nm != null && sRunning) {
                nm.notify(NOTIFICATION_ID, buildNotification(text));
            }
        } catch (Throwable ignored) {
            // Notification update is best-effort.
        }
    }

    private void ensureNotificationChannel() {
        NotificationManager nm = (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
        if (nm == null) return;
        NotificationChannel ch = new NotificationChannel(
                CHANNEL_ID,
                getString(R.string.nexa_wake_channel_name),
                NotificationManager.IMPORTANCE_LOW);
        ch.setDescription(getString(R.string.nexa_wake_channel_desc));
        ch.setShowBadge(false);
        ch.setSound(null, null);
        nm.createNotificationChannel(ch);
    }

    private Notification buildNotification(String statusLine) {
        int piFlags = PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE;

        Intent openIntent = new Intent(this, NexaActivity.class);
        openIntent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_SINGLE_TOP);
        openIntent.putExtra(NexaActivity.EXTRA_OPEN_MODE, "assistant");
        PendingIntent contentPi = PendingIntent.getActivity(this, 10, openIntent, piFlags);

        Intent listenIntent = new Intent(this, NexaWakeService.class);
        listenIntent.setAction(ACTION_LISTEN_NOW);
        PendingIntent listenPi = PendingIntent.getService(this, 11, listenIntent, piFlags);

        Intent pauseIntent = new Intent(this, NexaWakeService.class);
        pauseIntent.setAction(ACTION_TOGGLE_PAUSE);
        PendingIntent pausePi = PendingIntent.getService(this, 12, pauseIntent, piFlags);

        Intent stopIntent = new Intent(this, NexaWakeService.class);
        stopIntent.setAction(ACTION_STOP);
        PendingIntent stopPi = PendingIntent.getService(this, 13, stopIntent, piFlags);

        return new NotificationCompat.Builder(this, CHANNEL_ID)
                .setSmallIcon(R.drawable.icon)
                .setContentTitle("Nexa Assistant")
                .setContentText(statusLine)
                .setOngoing(true)
                .setSilent(true)
                .setPriority(NotificationCompat.PRIORITY_LOW)
                .setContentIntent(contentPi)
                .addAction(0, "Listen Now", listenPi)
                .addAction(0, sPaused ? "Resume" : "Pause", pausePi)
                .addAction(0, "Stop", stopPi)
                .build();
    }
}
