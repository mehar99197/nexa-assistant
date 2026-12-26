package org.nexa.phone;

import android.Manifest;
import android.app.Activity;
import android.app.role.RoleManager;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraManager;
import android.media.AudioManager;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.Uri;
import android.os.BatteryManager;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.PowerManager;
import android.os.SystemClock;
import android.provider.AlarmClock;
import android.provider.Settings;
import android.speech.tts.TextToSpeech;
import android.speech.tts.UtteranceProgressListener;
import android.util.Log;
import android.view.KeyEvent;

import androidx.core.app.ActivityCompat;
import androidx.core.content.ContextCompat;

import org.json.JSONArray;
import org.json.JSONObject;

import java.net.URLEncoder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.UUID;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;

/**
 * Full Android OS control helper invoked via JNI from C++ PhoneDeviceBridge:
 * app discovery & fuzzy launching, URLs/search, calls, SMS/WhatsApp/email, volume, media keys,
 * flashlight torch, alarms & timers, system Settings shortcuts, clipboard, device status,
 * native Android TextToSpeech fallback, and NexaWakeService / permission management.
 */
public final class NexaDeviceController {
    private static final String TAG = "NexaDeviceController";
    public static final String PREFS_NAME = "nexa_assistant_prefs";
    public static final String KEY_WAKE_ENABLED = "wake_enabled";
    public static final String KEY_AUTO_START_BOOT = "auto_start_boot";
    static final int REQ_ASSISTANT_PERMS = 4091;

    private static final Object TTS_LOCK = new Object();
    private static TextToSpeech sTts = null;
    private static boolean sTtsReady = false;
    private static boolean sTtsInitializing = false;
    private static String sPendingTtsText = null;
    private static final Set<String> ACTIVE_TTS_UTTERANCES = new HashSet<>();

    private static volatile boolean sTorchOn = false;
    private static volatile boolean sTorchCallbackRegistered = false;

    private static final Map<String, String[]> APP_ALIASES = new HashMap<>();
    static {
        APP_ALIASES.put("youtube", new String[]{"youtube", "com.google.android.youtube"});
        APP_ALIASES.put("whatsapp", new String[]{"whatsapp", "com.whatsapp", "com.whatsapp.w4b"});
        APP_ALIASES.put("chrome", new String[]{"chrome", "com.android.chrome"});
        APP_ALIASES.put("browser", new String[]{"chrome", "firefox", "brave", "opera", "browser"});
        APP_ALIASES.put("camera", new String[]{"camera", "opencamera", "gcam"});
        APP_ALIASES.put("settings", new String[]{"settings", "com.android.settings"});
        APP_ALIASES.put("messages", new String[]{"messages", "messaging", "sms"});
        APP_ALIASES.put("phone", new String[]{"phone", "dialer", "contacts"});
        APP_ALIASES.put("calculator", new String[]{"calculator", "calc"});
        APP_ALIASES.put("clock", new String[]{"clock", "deskclock", "alarm"});
        APP_ALIASES.put("maps", new String[]{"maps", "google maps", "com.google.android.apps.maps"});
        APP_ALIASES.put("gmail", new String[]{"gmail", "com.google.android.gm", "mail"});
        APP_ALIASES.put("spotify", new String[]{"spotify", "com.spotify.music"});
        APP_ALIASES.put("play store", new String[]{"play store", "google play", "com.android.vending"});
        APP_ALIASES.put("gallery", new String[]{"photos", "gallery"});
        APP_ALIASES.put("instagram", new String[]{"instagram", "com.instagram.android"});
        APP_ALIASES.put("telegram", new String[]{"telegram", "org.telegram.messenger"});
    }

    private NexaDeviceController() {}

    private static Context ctx() {
        return NexaNativeBridge.getAppContext();
    }

    // ---- Installed Apps ----

    public static String listInstalledAppsJson() {
        Context context = ctx();
        if (context == null) {
            return errorJson("Android context is not ready.");
        }
        try {
            PackageManager pm = context.getPackageManager();
            Intent query = new Intent(Intent.ACTION_MAIN);
            query.addCategory(Intent.CATEGORY_LAUNCHER);
            List<ResolveInfo> infos = pm.queryIntentActivities(query, 0);
            List<String> lines = new ArrayList<>();
            JSONArray apps = new JSONArray();
            for (ResolveInfo ri : infos) {
                if (ri.activityInfo == null) continue;
                String pkg = ri.activityInfo.packageName;
                CharSequence lblCs = ri.loadLabel(pm);
                String label = lblCs == null ? pkg : lblCs.toString().trim();
                JSONObject item = new JSONObject();
                item.put("label", label);
                item.put("package", pkg);
                apps.put(item);
                lines.add(label + " (" + pkg + ")");
            }
            Collections.sort(lines, String.CASE_INSENSITIVE_ORDER);
            JSONObject out = new JSONObject();
            out.put("ok", true);
            out.put("count", apps.length());
            out.put("apps", apps);
            out.put("message", "Installed apps (" + lines.size() + "): "
                    + String.join(", ", lines.subList(0, Math.min(lines.size(), 60))));
            return out.toString();
        } catch (Throwable t) {
            return errorJson("Could not list installed apps: " + t.getMessage());
        }
    }

    public static String openApp(String query) {
        Context context = ctx();
        if (context == null) {
            return errorJson("Android context is not ready.");
        }
        if (query == null || query.trim().isEmpty()) {
            return errorJson("Missing app name.");
        }
        String needle = query.trim().toLowerCase(Locale.ROOT);
        try {
            PackageManager pm = context.getPackageManager();
            // Direct package match first.
            Intent direct = pm.getLaunchIntentForPackage(query.trim());
            if (direct != null) {
                direct.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                context.startActivity(direct);
                return okJson("Opened " + query.trim() + ".");
            }

            Intent mainIntent = new Intent(Intent.ACTION_MAIN);
            mainIntent.addCategory(Intent.CATEGORY_LAUNCHER);
            List<ResolveInfo> infos = pm.queryIntentActivities(mainIntent, 0);

            List<String> candidates = new ArrayList<>();
            candidates.add(needle);
            String[] alias = APP_ALIASES.get(needle);
            if (alias != null) {
                Collections.addAll(candidates, alias);
            }

            ResolveInfo best = null;
            String bestLabel = null;
            int bestScore = 0;

            for (ResolveInfo ri : infos) {
                if (ri.activityInfo == null) continue;
                String pkg = ri.activityInfo.packageName == null
                        ? "" : ri.activityInfo.packageName.toLowerCase(Locale.ROOT);
                CharSequence lblCs = ri.loadLabel(pm);
                String labelOrig = lblCs == null ? pkg : lblCs.toString().trim();
                String label = labelOrig.toLowerCase(Locale.ROOT);

                int score = 0;
                for (String c : candidates) {
                    if (label.equals(c) || pkg.equals(c)) {
                        score = Math.max(score, 100);
                    } else if (label.startsWith(c)) {
                        score = Math.max(score, 85);
                    } else if (label.contains(c)) {
                        score = Math.max(score, 70);
                    } else if (pkg.contains(c)) {
                        score = Math.max(score, 55);
                    }
                }
                if (score > bestScore) {
                    bestScore = score;
                    best = ri;
                    bestLabel = labelOrig;
                }
            }

            if (best == null) {
                return errorJson("Could not find an installed app matching '" + query.trim() + "'.");
            }
            Intent launch = pm.getLaunchIntentForPackage(best.activityInfo.packageName);
            if (launch == null) {
                launch = new Intent(Intent.ACTION_MAIN);
                launch.addCategory(Intent.CATEGORY_LAUNCHER);
                launch.setClassName(best.activityInfo.packageName, best.activityInfo.name);
            }
            launch.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            context.startActivity(launch);
            return okJson("Opened " + bestLabel + ".");
        } catch (Throwable t) {
            return errorJson("Failed to open '" + query.trim() + "': " + t.getMessage());
        }
    }

    // ---- URL / Web Search / Call / Messages ----

    public static String openUrl(String urlOrQuery) {
        Context context = ctx();
        if (context == null) return errorJson("Android context is not ready.");
        if (urlOrQuery == null || urlOrQuery.trim().isEmpty()) return errorJson("Missing URL or query.");
        String raw = urlOrQuery.trim();
        String lower = raw.toLowerCase(Locale.ROOT);
        try {
            String target = raw;
            if (!lower.startsWith("http://") && !lower.startsWith("https://")) {
                // Reject non-HTTP(S) URI schemes (file:, content:, javascript:, intent:, etc.).
                int colon = lower.indexOf(':');
                int space = lower.indexOf(' ');
                if (colon > 0 && (space < 0 || colon < space)) {
                    String scheme = lower.substring(0, colon);
                    if (scheme.matches("[a-z][a-z0-9+.-]*")) {
                        return errorJson("Only http:// and https:// URLs are allowed.");
                    }
                }
                if (raw.contains(".") && !raw.contains(" ")) {
                    target = "https://" + raw;
                } else {
                    target = "https://www.google.com/search?q="
                            + URLEncoder.encode(raw, StandardCharsets.UTF_8.name());
                }
            }
            Intent intent = new Intent(Intent.ACTION_VIEW, Uri.parse(target));
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            context.startActivity(intent);
            return okJson("Opened " + target + ".");
        } catch (Throwable t) {
            return errorJson("Could not open URL: " + t.getMessage());
        }
    }

    public static String makeCall(String target) {
        Context context = ctx();
        if (context == null) return errorJson("Android context is not ready.");
        if (target == null || target.trim().isEmpty()) return errorJson("Missing phone number.");
        String cleaned = target.trim();
        try {
            Uri telUri = Uri.parse("tel:" + Uri.encode(cleaned));
            boolean canCall = ContextCompat.checkSelfPermission(context, Manifest.permission.CALL_PHONE)
                    == PackageManager.PERMISSION_GRANTED;
            Intent intent = new Intent(canCall ? Intent.ACTION_CALL : Intent.ACTION_DIAL, telUri);
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            context.startActivity(intent);
            return okJson((canCall ? "Calling " : "Opened dialer for ") + cleaned + ".");
        } catch (Throwable t) {
            return errorJson("Could not place call: " + t.getMessage());
        }
    }

    public static String sendSms(String recipient, String message, String via) {
        Context context = ctx();
        if (context == null) return errorJson("Android context is not ready.");
        if (recipient == null || recipient.trim().isEmpty()) return errorJson("Missing recipient.");
        String rec = recipient.trim();
        String msg = message == null ? "" : message;
        String channel = (via == null || via.trim().isEmpty()) ? "sms" : via.trim().toLowerCase(Locale.ROOT);
        try {
            if ("whatsapp".equals(channel)) {
                String digits = rec.replaceAll("[^0-9]", "");
                String url = "https://wa.me/" + digits + "?text="
                        + URLEncoder.encode(msg, StandardCharsets.UTF_8.name());
                Intent intent = new Intent(Intent.ACTION_VIEW, Uri.parse(url));
                intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                context.startActivity(intent);
                return okJson("Opened WhatsApp chat for " + rec + ".");
            }
            if ("email".equals(channel)) {
                Intent intent = new Intent(Intent.ACTION_SENDTO, Uri.parse("mailto:" + Uri.encode(rec)));
                intent.putExtra(Intent.EXTRA_TEXT, msg);
                intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                context.startActivity(intent);
                return okJson("Opened email composer for " + rec + ".");
            }
            Intent intent = new Intent(Intent.ACTION_SENDTO, Uri.parse("smsto:" + Uri.encode(rec)));
            intent.putExtra("sms_body", msg);
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            context.startActivity(intent);
            return okJson("Opened SMS composer for " + rec + ".");
        } catch (Throwable t) {
            return errorJson("Could not open " + channel + " composer: " + t.getMessage());
        }
    }

    // ---- Volume / Media / Flashlight / Alarm / Timer ----

    public static String controlVolume(String stream, String action, int levelPercent) {
        Context context = ctx();
        if (context == null) return errorJson("Android context is not ready.");
        try {
            AudioManager am = (AudioManager) context.getSystemService(Context.AUDIO_SERVICE);
            if (am == null) return errorJson("AudioManager unavailable.");
            int streamType = resolveAudioStream(stream);
            String act = action == null ? "get" : action.trim().toLowerCase(Locale.ROOT);
            int max = Math.max(1, am.getStreamMaxVolume(streamType));

            switch (act) {
                case "set": {
                    int clamped = Math.max(0, Math.min(100, levelPercent));
                    int idx = (int) Math.round((clamped / 100.0) * max);
                    am.setStreamVolume(streamType, idx, 0);
                    break;
                }
                case "up":
                    am.adjustStreamVolume(streamType, AudioManager.ADJUST_RAISE, 0);
                    break;
                case "down":
                    am.adjustStreamVolume(streamType, AudioManager.ADJUST_LOWER, 0);
                    break;
                case "mute":
                    am.adjustStreamVolume(streamType, AudioManager.ADJUST_MUTE, 0);
                    break;
                case "unmute":
                    am.adjustStreamVolume(streamType, AudioManager.ADJUST_UNMUTE, 0);
                    break;
                case "get":
                default:
                    break;
            }
            int cur = am.getStreamVolume(streamType);
            int pct = (int) Math.round((cur * 100.0) / max);
            boolean muted = am.isStreamMute(streamType);
            return okJson((stream == null || stream.isEmpty() ? "Media" : capitalize(stream))
                    + " volume is at " + pct + "%" + (muted ? " (muted)." : "."));
        } catch (Throwable t) {
            return errorJson("Volume control failed: " + t.getMessage());
        }
    }

    public static String controlMedia(String action) {
        Context context = ctx();
        if (context == null) return errorJson("Android context is not ready.");
        String act = action == null ? "" : action.trim().toLowerCase(Locale.ROOT);
        int keyCode;
        switch (act) {
            case "play":
                keyCode = KeyEvent.KEYCODE_MEDIA_PLAY;
                break;
            case "pause":
                keyCode = KeyEvent.KEYCODE_MEDIA_PAUSE;
                break;
            case "toggle":
                keyCode = KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE;
                break;
            case "next":
                keyCode = KeyEvent.KEYCODE_MEDIA_NEXT;
                break;
            case "previous":
                keyCode = KeyEvent.KEYCODE_MEDIA_PREVIOUS;
                break;
            case "stop":
                keyCode = KeyEvent.KEYCODE_MEDIA_STOP;
                break;
            default:
                return errorJson("Unknown media command: " + action);
        }
        try {
            AudioManager am = (AudioManager) context.getSystemService(Context.AUDIO_SERVICE);
            if (am == null) return errorJson("AudioManager unavailable.");
            long now = SystemClock.uptimeMillis();
            am.dispatchMediaKeyEvent(new KeyEvent(now, now, KeyEvent.ACTION_DOWN, keyCode, 0));
            am.dispatchMediaKeyEvent(new KeyEvent(now, now, KeyEvent.ACTION_UP, keyCode, 0));
            return okJson("Media " + act + " sent.");
        } catch (Throwable t) {
            return errorJson("Media control failed: " + t.getMessage());
        }
    }

    public static String setFlashlight(String mode) {
        Context context = ctx();
        if (context == null) return errorJson("Android context is not ready.");
        try {
            CameraManager cm = (CameraManager) context.getSystemService(Context.CAMERA_SERVICE);
            if (cm == null) return errorJson("CameraManager unavailable.");
            ensureTorchCallback(cm);
            String cameraId = findFlashCameraId(cm);
            if (cameraId == null) return errorJson("This device has no camera flashlight.");

            String m = mode == null ? "toggle" : mode.trim().toLowerCase(Locale.ROOT);
            boolean targetOn;
            if ("on".equals(m)) {
                targetOn = true;
            } else if ("off".equals(m)) {
                targetOn = false;
            } else {
                targetOn = !sTorchOn;
            }
            cm.setTorchMode(cameraId, targetOn);
            sTorchOn = targetOn;
            return okJson(targetOn ? "Flashlight turned on." : "Flashlight turned off.");
        } catch (Throwable t) {
            return errorJson("Flashlight failed: " + t.getMessage());
        }
    }

    public static String setAlarm(int hour, int minute, String label) {
        Context context = ctx();
        if (context == null) return errorJson("Android context is not ready.");
        if (hour < 0 || hour > 23 || minute < 0 || minute > 59) {
            return errorJson("Invalid alarm time.");
        }
        try {
            Intent intent = new Intent(AlarmClock.ACTION_SET_ALARM);
            intent.putExtra(AlarmClock.EXTRA_HOUR, hour);
            intent.putExtra(AlarmClock.EXTRA_MINUTES, minute);
            intent.putExtra(AlarmClock.EXTRA_SKIP_UI, true);
            if (label != null && !label.trim().isEmpty()) {
                intent.putExtra(AlarmClock.EXTRA_MESSAGE, label.trim());
            }
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            context.startActivity(intent);
            return okJson(String.format(Locale.US, "Alarm set for %02d:%02d.", hour, minute));
        } catch (Throwable t) {
            return errorJson("Could not set alarm: " + t.getMessage());
        }
    }

    public static String setTimer(int seconds, String label) {
        Context context = ctx();
        if (context == null) return errorJson("Android context is not ready.");
        if (seconds <= 0) return errorJson("Timer duration must be positive.");
        try {
            Intent intent = new Intent(AlarmClock.ACTION_SET_TIMER);
            intent.putExtra(AlarmClock.EXTRA_LENGTH, seconds);
            intent.putExtra(AlarmClock.EXTRA_SKIP_UI, true);
            if (label != null && !label.trim().isEmpty()) {
                intent.putExtra(AlarmClock.EXTRA_MESSAGE, label.trim());
            }
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            context.startActivity(intent);
            return okJson("Timer started for " + seconds + " seconds.");
        } catch (Throwable t) {
            return errorJson("Could not set timer: " + t.getMessage());
        }
    }

    // ---- Settings / Clipboard / Device Info ----

    public static String openSettings(String section) {
        Context context = ctx();
        if (context == null) return errorJson("Android context is not ready.");
        String sec = section == null ? "general" : section.trim().toLowerCase(Locale.ROOT);
        try {
            Intent intent;
            switch (sec) {
                case "wifi":
                    intent = new Intent(Settings.ACTION_WIFI_SETTINGS);
                    break;
                case "bluetooth":
                    intent = new Intent(Settings.ACTION_BLUETOOTH_SETTINGS);
                    break;
                case "display":
                    intent = new Intent(Settings.ACTION_DISPLAY_SETTINGS);
                    break;
                case "battery":
                    intent = new Intent(Intent.ACTION_POWER_USAGE_SUMMARY);
                    break;
                case "accessibility":
                    intent = new Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS);
                    break;
                case "assistant":
                    intent = new Intent(Settings.ACTION_VOICE_INPUT_SETTINGS);
                    break;
                case "battery_optimization":
                    intent = new Intent(Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS,
                            Uri.parse("package:" + context.getPackageName()));
                    break;
                case "apps":
                    intent = new Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS,
                            Uri.parse("package:" + context.getPackageName()));
                    break;
                case "location":
                    intent = new Intent(Settings.ACTION_LOCATION_SOURCE_SETTINGS);
                    break;
                case "sound":
                    intent = new Intent(Settings.ACTION_SOUND_SETTINGS);
                    break;
                case "notifications":
                    intent = new Intent(Settings.ACTION_APP_NOTIFICATION_SETTINGS);
                    intent.putExtra(Settings.EXTRA_APP_PACKAGE, context.getPackageName());
                    break;
                case "general":
                default:
                    intent = new Intent(Settings.ACTION_SETTINGS);
                    break;
            }
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            try {
                context.startActivity(intent);
            } catch (Throwable fallbackErr) {
                if ("battery_optimization".equals(sec)) {
                    Intent fb = new Intent(Settings.ACTION_IGNORE_BATTERY_OPTIMIZATION_SETTINGS);
                    fb.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                    context.startActivity(fb);
                } else if ("assistant".equals(sec)) {
                    Intent fb = new Intent(Settings.ACTION_MANAGE_DEFAULT_APPS_SETTINGS);
                    fb.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                    context.startActivity(fb);
                } else {
                    throw fallbackErr;
                }
            }
            return okJson("Opened Android " + sec + " settings.");
        } catch (Throwable t) {
            return errorJson("Could not open " + sec + " settings: " + t.getMessage());
        }
    }

    public static String clipboardAction(String action, String text) {
        Context context = ctx();
        if (context == null) return errorJson("Android context is not ready.");
        String act = action == null ? "get" : action.trim().toLowerCase(Locale.ROOT);
        if (Looper.myLooper() == Looper.getMainLooper()) {
            return runClipboardOnMain(context, act, text);
        }
        CountDownLatch latch = new CountDownLatch(1);
        AtomicReference<String> res = new AtomicReference<>(errorJson("Clipboard timeout."));
        new Handler(Looper.getMainLooper()).post(() -> {
            res.set(runClipboardOnMain(context, act, text));
            latch.countDown();
        });
        try {
            latch.await(2000L, TimeUnit.MILLISECONDS);
        } catch (InterruptedException ignored) {
            Thread.currentThread().interrupt();
        }
        return res.get();
    }

    private static String runClipboardOnMain(Context context, String act, String text) {
        try {
            ClipboardManager cm = (ClipboardManager) context.getSystemService(Context.CLIPBOARD_SERVICE);
            if (cm == null) return errorJson("Clipboard unavailable.");
            if ("set".equals(act)) {
                cm.setPrimaryClip(ClipData.newPlainText("Nexa", text == null ? "" : text));
                return okJson("Copied text to clipboard.");
            }
            ClipData clip = cm.getPrimaryClip();
            if (clip == null || clip.getItemCount() == 0) {
                return okJson("Clipboard is empty.");
            }
            CharSequence cs = clip.getItemAt(0).coerceToText(context);
            return okJson(cs == null ? "" : cs.toString());
        } catch (Throwable t) {
            return errorJson("Clipboard error: " + t.getMessage());
        }
    }

    public static String getDeviceInfoJson() {
        Context context = ctx();
        if (context == null) return errorJson("Android context is not ready.");
        try {
            JSONObject info = new JSONObject();
            info.put("ok", true);
            info.put("model", Build.MANUFACTURER + " " + Build.MODEL);
            info.put("androidVersion", Build.VERSION.RELEASE);
            info.put("sdkInt", Build.VERSION.SDK_INT);

            Intent battery = context.registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
            if (battery != null) {
                int level = battery.getIntExtra(BatteryManager.EXTRA_LEVEL, -1);
                int scale = battery.getIntExtra(BatteryManager.EXTRA_SCALE, 100);
                int status = battery.getIntExtra(BatteryManager.EXTRA_STATUS, -1);
                int pct = (level >= 0 && scale > 0) ? (int) Math.round((level * 100.0) / scale) : -1;
                boolean charging = status == BatteryManager.BATTERY_STATUS_CHARGING
                        || status == BatteryManager.BATTERY_STATUS_FULL;
                info.put("batteryPercent", pct);
                info.put("charging", charging);
            }

            info.put("network", detectNetworkType(context));
            info.put("flashlightOn", sTorchOn);
            AudioManager am = (AudioManager) context.getSystemService(Context.AUDIO_SERVICE);
            if (am != null) {
                int maxM = Math.max(1, am.getStreamMaxVolume(AudioManager.STREAM_MUSIC));
                info.put("mediaVolumePercent", (int) Math.round(am.getStreamVolume(AudioManager.STREAM_MUSIC) * 100.0 / maxM));
            }
            info.put("accessibilityEnabled", isAccessibilityEnabled(context));
            info.put("defaultAssistant", isDefaultAssistant(context));
            info.put("wakeServiceRunning", NexaWakeService.isRunning());
            info.put("batteryOptimizationIgnored", isBatteryOptimizationIgnored(context));
            return info.toString();
        } catch (Throwable t) {
            return errorJson("Could not read device info: " + t.getMessage());
        }
    }

    // ---- Android Native TextToSpeech Fallback ----

    public static boolean speakText(String text) {
        Context context = ctx();
        if (context == null || text == null || text.trim().isEmpty()) {
            return false;
        }
        String utterance = text.trim();
        synchronized (TTS_LOCK) {
            if (sTts != null && sTtsReady) {
                String id = "nexa-" + UUID.randomUUID();
                ACTIVE_TTS_UTTERANCES.add(id);
                NexaWakeService.setTtsSpeaking(true);
                int rc = sTts.speak(utterance, TextToSpeech.QUEUE_ADD, null, id);
                if (rc != TextToSpeech.SUCCESS) {
                    ACTIVE_TTS_UTTERANCES.remove(id);
                    if (ACTIVE_TTS_UTTERANCES.isEmpty()) {
                        NexaWakeService.setTtsSpeaking(false);
                    }
                    return false;
                }
                return true;
            }
            sPendingTtsText = utterance;
            if (!sTtsInitializing) {
                sTtsInitializing = true;
                new Handler(Looper.getMainLooper()).post(() -> initTtsOnMain(context));
            }
            return true;
        }
    }

    public static void stopSpeaking() {
        synchronized (TTS_LOCK) {
            sPendingTtsText = null;
            ACTIVE_TTS_UTTERANCES.clear();
            if (sTts != null) {
                try {
                    sTts.stop();
                } catch (Throwable ignored) {
                    // Best-effort stop.
                }
            }
        }
        NexaWakeService.setTtsSpeaking(false);
    }

    private static void markUtteranceFinished(String utteranceId) {
        boolean stillSpeaking;
        synchronized (TTS_LOCK) {
            if (utteranceId != null) {
                ACTIVE_TTS_UTTERANCES.remove(utteranceId);
            } else {
                ACTIVE_TTS_UTTERANCES.clear();
            }
            stillSpeaking = !ACTIVE_TTS_UTTERANCES.isEmpty();
        }
        if (!stillSpeaking) {
            NexaWakeService.setTtsSpeaking(false);
        }
    }

    private static void initTtsOnMain(Context context) {
        try {
            AtomicReference<TextToSpeech> createdRef = new AtomicReference<>(null);
            final boolean[] initDone = new boolean[]{false};
            final int[] initStatus = new int[]{TextToSpeech.ERROR};

            TextToSpeech tts = new TextToSpeech(context.getApplicationContext(), status -> {
                TextToSpeech instance;
                String pending = null;
                boolean shouldShutdown = false;
                synchronized (TTS_LOCK) {
                    instance = createdRef.get();
                    if (instance == null) {
                        // Callback arrived synchronously before constructor returned; defer completion.
                        initDone[0] = true;
                        initStatus[0] = status;
                        return;
                    }
                    sTtsInitializing = false;
                    if (status == TextToSpeech.SUCCESS) {
                        sTts = instance;
                        sTtsReady = true;
                        try {
                            instance.setLanguage(Locale.getDefault());
                        } catch (Throwable ignored) {
                            // Keep engine default locale.
                        }
                        pending = sPendingTtsText;
                        sPendingTtsText = null;
                    } else {
                        sTtsReady = false;
                        sPendingTtsText = null;
                        shouldShutdown = true;
                    }
                }
                if (shouldShutdown) {
                    try {
                        instance.shutdown();
                    } catch (Throwable ignored) {
                        // Ignore cleanup error.
                    }
                } else if (pending != null && !pending.isEmpty()) {
                    speakText(pending);
                }
            });
            tts.setOnUtteranceProgressListener(new UtteranceProgressListener() {
                @Override
                public void onStart(String utteranceId) {
                    NexaWakeService.setTtsSpeaking(true);
                }

                @Override
                public void onDone(String utteranceId) {
                    markUtteranceFinished(utteranceId);
                }

                @Override
                @Deprecated
                public void onError(String utteranceId) {
                    markUtteranceFinished(utteranceId);
                }

                @Override
                public void onError(String utteranceId, int errorCode) {
                    markUtteranceFinished(utteranceId);
                }
            });

            String syncPending = null;
            boolean syncShutdown = false;
            synchronized (TTS_LOCK) {
                createdRef.set(tts);
                if (initDone[0]) {
                    sTtsInitializing = false;
                    if (initStatus[0] == TextToSpeech.SUCCESS) {
                        sTts = tts;
                        sTtsReady = true;
                        try {
                            tts.setLanguage(Locale.getDefault());
                        } catch (Throwable ignored) {
                            // Keep engine default locale.
                        }
                        syncPending = sPendingTtsText;
                        sPendingTtsText = null;
                    } else {
                        sTtsReady = false;
                        sPendingTtsText = null;
                        syncShutdown = true;
                    }
                }
            }
            if (syncShutdown) {
                try {
                    tts.shutdown();
                } catch (Throwable ignored) {
                    // Ignore cleanup error.
                }
            } else if (syncPending != null && !syncPending.isEmpty()) {
                speakText(syncPending);
            }
        } catch (Throwable t) {
            synchronized (TTS_LOCK) {
                sTtsInitializing = false;
                sTtsReady = false;
            }
            Log.w(TAG, "Android TTS initialization failed: " + t.getMessage());
        }
    }

    // ---- Assistant Status, Wake Service & Permissions ----

    public static String getAssistantStatusJson() {
        Context context = ctx();
        JSONObject out = new JSONObject();
        try {
            out.put("accessibilityEnabled", context != null && isAccessibilityEnabled(context));
            out.put("defaultAssistant", context != null && isDefaultAssistant(context));
            out.put("wakeServiceRunning", NexaWakeService.isRunning());
            out.put("wakeServicePaused", NexaWakeService.isPaused());
            out.put("batteryOptimizationIgnored", context != null && isBatteryOptimizationIgnored(context));
            out.put("wakeStatus", NexaWakeService.getStatusText());
        } catch (Throwable ignored) {
            // Return partial status.
        }
        return out.toString();
    }

    public static boolean setWakeServiceEnabled(boolean enabled, boolean autoStartOnBoot) {
        Context context = ctx();
        if (context == null) return false;
        SharedPreferences prefs = context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE);
        prefs.edit()
                .putBoolean(KEY_WAKE_ENABLED, enabled)
                .putBoolean(KEY_AUTO_START_BOOT, autoStartOnBoot)
                .apply();
        if (enabled) {
            return NexaWakeService.start(context);
        } else {
            NexaWakeService.stop(context);
            return true;
        }
    }

    public static void setForegroundMicBusy(boolean busy) {
        NexaWakeService.setForegroundMicBusy(busy);
    }

    public static void setExternalTtsSpeaking(boolean speaking) {
        NexaWakeService.setExternalTtsSpeaking(speaking);
    }

    public static void requestAssistantPermissions() {
        Activity act = NexaNativeBridge.getCurrentActivity();
        if (act == null) return;
        List<String> needed = new ArrayList<>();
        if (ContextCompat.checkSelfPermission(act, Manifest.permission.RECORD_AUDIO)
                != PackageManager.PERMISSION_GRANTED) {
            needed.add(Manifest.permission.RECORD_AUDIO);
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU
                && ContextCompat.checkSelfPermission(act, Manifest.permission.POST_NOTIFICATIONS)
                != PackageManager.PERMISSION_GRANTED) {
            needed.add(Manifest.permission.POST_NOTIFICATIONS);
        }
        if (!needed.isEmpty()) {
            new Handler(Looper.getMainLooper()).post(() -> {
                try {
                    ActivityCompat.requestPermissions(act, needed.toArray(new String[0]), REQ_ASSISTANT_PERMS);
                } catch (Throwable t) {
                    Log.w(TAG, "requestPermissions failed: " + t.getMessage());
                }
            });
        }
    }

    public static boolean isAccessibilityEnabled(Context context) {
        if (NexaAccessibilityService.isRunning()) return true;
        try {
            String enabled = Settings.Secure.getString(
                    context.getContentResolver(), Settings.Secure.ENABLED_ACCESSIBILITY_SERVICES);
            if (enabled == null) return false;
            String expected = context.getPackageName() + "/" + NexaAccessibilityService.class.getName();
            String shortName = context.getPackageName() + "/.NexaAccessibilityService";
            return enabled.contains(expected) || enabled.contains(shortName);
        } catch (Throwable ignored) {
            return false;
        }
    }

    public static boolean isDefaultAssistant(Context context) {
        if (NexaVoiceInteractionService.isActiveService()) return true;
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            try {
                RoleManager rm = (RoleManager) context.getSystemService(Context.ROLE_SERVICE);
                if (rm != null && rm.isRoleHeld(RoleManager.ROLE_ASSISTANT)) {
                    return true;
                }
            } catch (Throwable ignored) {
                // Fall back to Settings.Secure inspection.
            }
        }
        try {
            String pkg = context.getPackageName();
            String assist = Settings.Secure.getString(context.getContentResolver(), "assistant");
            if (assist != null && assist.contains(pkg)) return true;
            String vis = Settings.Secure.getString(context.getContentResolver(), "voice_interaction_service");
            return vis != null && vis.contains(pkg);
        } catch (Throwable ignored) {
            return false;
        }
    }

    public static boolean isBatteryOptimizationIgnored(Context context) {
        try {
            PowerManager pm = (PowerManager) context.getSystemService(Context.POWER_SERVICE);
            return pm != null && pm.isIgnoringBatteryOptimizations(context.getPackageName());
        } catch (Throwable ignored) {
            return false;
        }
    }

    // ---- Internal Helpers ----

    private static int resolveAudioStream(String stream) {
        if (stream == null) return AudioManager.STREAM_MUSIC;
        switch (stream.trim().toLowerCase(Locale.ROOT)) {
            case "ring":
                return AudioManager.STREAM_RING;
            case "alarm":
                return AudioManager.STREAM_ALARM;
            case "notification":
                return AudioManager.STREAM_NOTIFICATION;
            case "call":
                return AudioManager.STREAM_VOICE_CALL;
            case "media":
            case "music":
            default:
                return AudioManager.STREAM_MUSIC;
        }
    }

    private static String findFlashCameraId(CameraManager cm) {
        try {
            for (String id : cm.getCameraIdList()) {
                CameraCharacteristics cc = cm.getCameraCharacteristics(id);
                Boolean hasFlash = cc.get(CameraCharacteristics.FLASH_INFO_AVAILABLE);
                Integer facing = cc.get(CameraCharacteristics.LENS_FACING);
                if (Boolean.TRUE.equals(hasFlash)
                        && (facing == null || facing == CameraCharacteristics.LENS_FACING_BACK)) {
                    return id;
                }
            }
            for (String id : cm.getCameraIdList()) {
                CameraCharacteristics cc = cm.getCameraCharacteristics(id);
                if (Boolean.TRUE.equals(cc.get(CameraCharacteristics.FLASH_INFO_AVAILABLE))) {
                    return id;
                }
            }
        } catch (Throwable ignored) {
            // No flash camera.
        }
        return null;
    }

    private static void ensureTorchCallback(CameraManager cm) {
        if (sTorchCallbackRegistered) return;
        sTorchCallbackRegistered = true;
        try {
            cm.registerTorchCallback(new CameraManager.TorchCallback() {
                @Override
                public void onTorchModeChanged(String cameraId, boolean enabled) {
                    sTorchOn = enabled;
                }
            }, new Handler(Looper.getMainLooper()));
        } catch (Throwable ignored) {
            // Best-effort state tracking.
        }
    }

    private static String detectNetworkType(Context context) {
        try {
            ConnectivityManager cm = (ConnectivityManager) context.getSystemService(Context.CONNECTIVITY_SERVICE);
            if (cm == null) return "unknown";
            Network active = cm.getActiveNetwork();
            if (active == null) return "offline";
            NetworkCapabilities caps = cm.getNetworkCapabilities(active);
            if (caps == null) return "offline";
            if (caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)) return "Wi-Fi";
            if (caps.hasTransport(NetworkCapabilities.TRANSPORT_CELLULAR)) return "Mobile data";
            if (caps.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET)) return "Ethernet";
            return "connected";
        } catch (Throwable ignored) {
            return "unknown";
        }
    }

    private static String capitalize(String s) {
        if (s == null || s.isEmpty()) return "";
        return Character.toUpperCase(s.charAt(0)) + s.substring(1);
    }

    private static String okJson(String message) {
        try {
            JSONObject o = new JSONObject();
            o.put("ok", true);
            o.put("message", message);
            return o.toString();
        } catch (Throwable ignored) {
            return "{\"ok\":true}";
        }
    }

    private static String errorJson(String error) {
        try {
            JSONObject o = new JSONObject();
            o.put("ok", false);
            o.put("error", error);
            return o.toString();
        } catch (Throwable ignored) {
            return "{\"ok\":false,\"error\":\"Device error\"}";
        }
    }
}
