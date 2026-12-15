package org.nexa.phone;

import android.Manifest;
import android.app.Activity;
import android.app.SearchManager;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.database.Cursor;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.ImageFormat;
import android.graphics.SurfaceTexture;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.media.AudioManager;
import android.media.Image;
import android.media.ImageReader;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.Uri;
import android.os.BatteryManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.os.SystemClock;
import android.provider.AlarmClock;
import android.provider.ContactsContract;
import android.provider.Settings;
import android.speech.RecognitionListener;
import android.speech.RecognitionService;
import android.speech.RecognizerIntent;
import android.speech.SpeechRecognizer;
import android.speech.tts.TextToSpeech;
import android.speech.tts.UtteranceProgressListener;
import android.util.Base64;
import android.util.Size;
import android.view.KeyEvent;
import android.view.Surface;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.net.URLEncoder;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicReference;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

public final class NexaAndroidBridge {
    private static final String PREFS_NAME = "nexa_assistant_prefs";
    private static final Handler sMainHandler = new Handler(Looper.getMainLooper());
    private static final ConcurrentLinkedQueue<JSONObject> sEvents = new ConcurrentLinkedQueue<>();
    private static volatile boolean sTorchOn = false;
    private static volatile boolean sListening = false;
    private static volatile boolean sSpeaking = false;
    private static SpeechRecognizer sRecognizer;
    private static TextToSpeech sTts;
    private static volatile boolean sTtsReady = false;
    private static volatile String sPendingSpeech = null;
    private static volatile Runnable sTtsDoneListener = null;
    private static volatile boolean sPcOnline = false;
    private static volatile boolean sProEntitled = false;
    private static volatile String sProPlan = "";

    public interface OverlayPcListener {
        void onPcUpdate(String status, String text, boolean done);
    }
    private static volatile OverlayPcListener sOverlayPcListener = null;

    private static final Map<String, String[]> APP_SYNONYMS = new HashMap<>();
    static {
        APP_SYNONYMS.put("whatsapp", new String[]{"com.whatsapp", "com.whatsapp.w4b", "whatsapp"});
        APP_SYNONYMS.put("youtube", new String[]{"com.google.android.youtube", "youtube"});
        APP_SYNONYMS.put("chrome", new String[]{"com.android.chrome", "chrome"});
        APP_SYNONYMS.put("browser", new String[]{"com.android.chrome", "org.mozilla.firefox", "browser"});
        APP_SYNONYMS.put("firefox", new String[]{"org.mozilla.firefox", "firefox"});
        APP_SYNONYMS.put("camera", new String[]{"camera"});
        APP_SYNONYMS.put("settings", new String[]{"com.android.settings", "settings"});
        APP_SYNONYMS.put("maps", new String[]{"com.google.android.apps.maps", "maps"});
        APP_SYNONYMS.put("gmail", new String[]{"com.google.android.gm", "gmail"});
        APP_SYNONYMS.put("messages", new String[]{"com.google.android.apps.messaging", "messages", "messaging"});
        APP_SYNONYMS.put("sms", new String[]{"com.google.android.apps.messaging", "messages", "messaging"});
        APP_SYNONYMS.put("phone", new String[]{"com.google.android.dialer", "com.android.dialer", "phone"});
        APP_SYNONYMS.put("dialer", new String[]{"com.google.android.dialer", "com.android.dialer", "phone"});
        APP_SYNONYMS.put("clock", new String[]{"com.google.android.deskclock", "clock"});
        APP_SYNONYMS.put("calculator", new String[]{"com.google.android.calculator", "calculator"});
        APP_SYNONYMS.put("spotify", new String[]{"com.spotify.music", "spotify"});
        APP_SYNONYMS.put("instagram", new String[]{"com.instagram.android", "instagram"});
        APP_SYNONYMS.put("telegram", new String[]{"org.telegram.messenger", "telegram"});
        APP_SYNONYMS.put("photos", new String[]{"com.google.android.apps.photos", "photos", "gallery"});
        APP_SYNONYMS.put("gallery", new String[]{"gallery", "com.google.android.apps.photos", "photos"});
        APP_SYNONYMS.put("play store", new String[]{"com.android.vending", "play store"});
        APP_SYNONYMS.put("facebook", new String[]{"com.facebook.katana", "facebook"});
        APP_SYNONYMS.put("tiktok", new String[]{"com.zhiliaoapp.musically", "com.ss.android.ugc.trill", "tiktok"});
    }

    private NexaAndroidBridge() {}

    private static void pushEvent(String type, String key, String value) {
        try {
            JSONObject o = new JSONObject();
            o.put("type", type);
            if (key != null) o.put(key, value != null ? value : "");
            sEvents.add(o);
        } catch (Throwable ignored) {}
    }

    public static void onActivityIntent(Activity activity, Intent intent) {
        if (intent == null) return;
        try {
            String action = intent.getAction();
            String addr = intent.getStringExtra("nexa.address");
            String code = intent.getStringExtra("nexa.code");
            if (addr != null && !addr.isEmpty() && code != null && !code.isEmpty()) {
                JSONObject o = new JSONObject();
                o.put("type", "pair");
                o.put("address", addr.trim());
                o.put("code", code.trim());
                String name = intent.getStringExtra("nexa.name");
                o.put("name", name != null ? name.trim() : "");
                sEvents.add(o);
                return;
            }
            boolean isAssist = Intent.ACTION_ASSIST.equals(action)
                    || Intent.ACTION_VOICE_COMMAND.equals(action)
                    || "android.intent.action.SEARCH_LONG_PRESS".equals(action)
                    || "android.speech.action.WEB_SEARCH".equals(action)
                    || intent.getBooleanExtra("nexa.assist", false);
            if (isAssist) {
                String query = intent.getStringExtra("nexa.query");
                if (query == null || query.isEmpty()) query = intent.getStringExtra(SearchManager.QUERY);
                if (query == null || query.isEmpty()) query = intent.getStringExtra(Intent.EXTRA_TEXT);
                pushEvent("assist", "query", query != null ? query.trim() : "");
            }
        } catch (Throwable ignored) {}
    }

    public static String consumePendingEventsJson() {
        JSONArray arr = new JSONArray();
        JSONObject item;
        while ((item = sEvents.poll()) != null) {
            arr.put(item);
        }
        return arr.toString();
    }

    public static void syncAssistantConfig(Context ctx, String baseUrl, String apiKey, String model, boolean speakReplies) {
        if (ctx == null) return;
        try {
            SharedPreferences prefs = ctx.getApplicationContext().getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE);
            prefs.edit()
                    .putString("aiBaseUrl", baseUrl != null ? baseUrl.trim() : "")
                    .putString("aiApiKey", apiKey != null ? apiKey.trim() : "")
                    .putString("aiModel", model != null ? model.trim() : "")
                    .putBoolean("speakReplies", speakReplies)
                    .apply();
        } catch (Throwable ignored) {}
    }

    public static SharedPreferences assistantPrefs(Context ctx) {
        return ctx.getApplicationContext().getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE);
    }

    public static void setPcRelayState(boolean pcOnline, boolean proEntitled, String proPlan) {
        sPcOnline = pcOnline;
        sProEntitled = proEntitled;
        sProPlan = proPlan != null ? proPlan.trim() : "";
    }

    public static boolean isPcOnline() {
        return sPcOnline;
    }

    public static boolean isProEntitled() {
        return sProEntitled;
    }

    public static String proPlan() {
        return sProPlan;
    }

    public static void setOverlayPcListener(OverlayPcListener listener) {
        sOverlayPcListener = listener;
    }

    public static void pushOverlayPcUpdate(String status, String text, boolean done) {
        final OverlayPcListener listener = sOverlayPcListener;
        if (listener == null) return;
        sMainHandler.post(() -> {
            try {
                listener.onPcUpdate(status != null ? status : "", text != null ? text : "", done);
            } catch (Throwable ignored) {}
        });
    }

    public static void requestPcFromOverlay(String prompt) {
        if (prompt == null || prompt.trim().isEmpty()) return;
        pushEvent("pc_overlay_ask", "text", prompt.trim());
    }

    public static void requestPcImageFromOverlay(String prompt, String filePath) {
        if (filePath == null || filePath.trim().isEmpty()) return;
        try {
            JSONObject o = new JSONObject();
            o.put("type", "pc_overlay_image");
            o.put("text", prompt != null ? prompt.trim() : "");
            o.put("address", filePath.trim());
            sEvents.add(o);
        } catch (Throwable ignored) {}
    }

    public static void requestPcControlFromOverlay(String control, boolean enabled) {
        if (control == null || control.trim().isEmpty()) return;
        pushEvent("pc_overlay_control", "text", control.trim() + ":" + (enabled ? "1" : "0"));
    }

    public static void setTtsDoneListener(Runnable listener) {
        sTtsDoneListener = listener;
    }

    @SuppressWarnings("deprecation")
    public static String captureCameraJpegBase64(Context ctx, String facing) {
        if (ctx == null) return "ERR: Android context unavailable.";
        if (ctx.checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            return "ERR: Camera permission is not granted. Allow Camera for Nexa in Settings.";
        }
        HandlerThread bgThread = null;
        ImageReader reader = null;
        SurfaceTexture dummyTex = null;
        Surface previewSurface = null;
        final AtomicReference<CameraDevice> devRef = new AtomicReference<>();
        final AtomicReference<CameraCaptureSession> sessionRef = new AtomicReference<>();
        try {
            CameraManager cm = (CameraManager) ctx.getSystemService(Context.CAMERA_SERVICE);
            if (cm == null) return "ERR: Camera service unavailable.";
            String[] ids = cm.getCameraIdList();
            if (ids == null || ids.length == 0) return "ERR: No camera found on this device.";

            int desiredFacing = "front".equalsIgnoreCase(facing != null ? facing.trim() : "")
                    ? CameraCharacteristics.LENS_FACING_FRONT
                    : CameraCharacteristics.LENS_FACING_BACK;
            String chosenId = ids[0];
            int sensorOrientation = 90;
            Size captureSize = new Size(960, 720);
            for (String id : ids) {
                CameraCharacteristics cc = cm.getCameraCharacteristics(id);
                Integer lens = cc.get(CameraCharacteristics.LENS_FACING);
                if (lens != null && lens == desiredFacing) {
                    chosenId = id;
                    Integer ori = cc.get(CameraCharacteristics.SENSOR_ORIENTATION);
                    if (ori != null) sensorOrientation = ori;
                    StreamConfigurationMap map = cc.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP);
                    if (map != null) {
                        Size[] jpegSizes = map.getOutputSizes(ImageFormat.JPEG);
                        if (jpegSizes != null && jpegSizes.length > 0) {
                            Size best = jpegSizes[0];
                            int bestDiff = Integer.MAX_VALUE;
                            for (Size sz : jpegSizes) {
                                int maxDim = Math.max(sz.getWidth(), sz.getHeight());
                                int diff = Math.abs(maxDim - 960);
                                if (maxDim >= 480 && maxDim <= 1600 && diff < bestDiff) {
                                    bestDiff = diff;
                                    best = sz;
                                }
                            }
                            captureSize = best;
                        }
                    }
                    break;
                }
            }

            bgThread = new HandlerThread("NexaCameraSnap");
            bgThread.start();
            final Handler bgHandler = new Handler(bgThread.getLooper());
            final CountDownLatch latch = new CountDownLatch(1);
            final AtomicReference<String> resultRef = new AtomicReference<>("ERR: Camera capture timed out.");
            final AtomicBoolean gotFrame = new AtomicBoolean(false);

            reader = ImageReader.newInstance(captureSize.getWidth(), captureSize.getHeight(), ImageFormat.JPEG, 2);
            final ImageReader finalReader = reader;
            reader.setOnImageAvailableListener(ir -> {
                if (!gotFrame.compareAndSet(false, true)) return;
                Image img = null;
                try {
                    img = ir.acquireLatestImage();
                    if (img == null) {
                        resultRef.set("ERR: Empty camera image.");
                    } else {
                        ByteBuffer buf = img.getPlanes()[0].getBuffer();
                        byte[] rawBytes = new byte[buf.remaining()];
                        buf.get(rawBytes);
                        byte[] finalJpeg = compressJpegBytes(rawBytes, 960, 78);
                        String b64 = Base64.encodeToString(finalJpeg, Base64.NO_WRAP);
                        resultRef.set("OK_B64:" + b64);
                    }
                } catch (Throwable t) {
                    resultRef.set("ERR: Camera decode failed: " + t.getMessage());
                } finally {
                    if (img != null) {
                        try { img.close(); } catch (Throwable ignored) {}
                    }
                    latch.countDown();
                }
            }, bgHandler);

            dummyTex = new SurfaceTexture(10);
            dummyTex.setDefaultBufferSize(640, 480);
            previewSurface = new Surface(dummyTex);
            final Surface finalPreview = previewSurface;
            final int finalOrientation = sensorOrientation;

            cm.openCamera(chosenId, new CameraDevice.StateCallback() {
                @Override
                public void onOpened(CameraDevice camera) {
                    devRef.set(camera);
                    try {
                        camera.createCaptureSession(
                                Arrays.asList(finalPreview, finalReader.getSurface()),
                                new CameraCaptureSession.StateCallback() {
                                    @Override
                                    public void onConfigured(CameraCaptureSession session) {
                                        sessionRef.set(session);
                                        try {
                                            CaptureRequest.Builder preview = camera.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW);
                                            preview.addTarget(finalPreview);
                                            preview.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_PICTURE);
                                            preview.set(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_ON);
                                            session.setRepeatingRequest(preview.build(), null, bgHandler);

                                            bgHandler.postDelayed(() -> {
                                                if (gotFrame.get()) return;
                                                try {
                                                    CaptureRequest.Builder still = camera.createCaptureRequest(CameraDevice.TEMPLATE_STILL_CAPTURE);
                                                    still.addTarget(finalReader.getSurface());
                                                    still.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_PICTURE);
                                                    still.set(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_ON);
                                                    still.set(CaptureRequest.JPEG_ORIENTATION, finalOrientation);
                                                    session.capture(still.build(), null, bgHandler);
                                                } catch (Throwable t) {
                                                    resultRef.set("ERR: Still capture failed: " + t.getMessage());
                                                    latch.countDown();
                                                }
                                            }, 240);
                                        } catch (Throwable t) {
                                            resultRef.set("ERR: Camera preview failed: " + t.getMessage());
                                            latch.countDown();
                                        }
                                    }

                                    @Override
                                    public void onConfigureFailed(CameraCaptureSession session) {
                                        resultRef.set("ERR: Camera session configuration failed.");
                                        latch.countDown();
                                    }
                                }, bgHandler);
                    } catch (Throwable t) {
                        resultRef.set("ERR: Could not create camera session: " + t.getMessage());
                        latch.countDown();
                    }
                }

                @Override
                public void onDisconnected(CameraDevice camera) {
                    resultRef.set("ERR: Camera disconnected.");
                    latch.countDown();
                }

                @Override
                public void onError(CameraDevice camera, int error) {
                    resultRef.set("ERR: Camera device error (" + error + ").");
                    latch.countDown();
                }
            }, bgHandler);

            latch.await(5500, TimeUnit.MILLISECONDS);
            return resultRef.get();
        } catch (Throwable t) {
            return "ERR: Camera capture error: " + t.getMessage();
        } finally {
            CameraCaptureSession sess = sessionRef.get();
            if (sess != null) {
                try { sess.stopRepeating(); } catch (Throwable ignored) {}
                try { sess.close(); } catch (Throwable ignored) {}
            }
            CameraDevice dev = devRef.get();
            if (dev != null) {
                try { dev.close(); } catch (Throwable ignored) {}
            }
            if (reader != null) {
                try { reader.close(); } catch (Throwable ignored) {}
            }
            if (previewSurface != null) {
                try { previewSurface.release(); } catch (Throwable ignored) {}
            }
            if (dummyTex != null) {
                try { dummyTex.release(); } catch (Throwable ignored) {}
            }
            if (bgThread != null) {
                try { bgThread.quitSafely(); } catch (Throwable ignored) {}
            }
        }
    }

    public static byte[] compressBitmapToJpeg(Bitmap bmp, int maxDim, int quality) {
        if (bmp == null) return null;
        Bitmap scaled = bmp;
        int w = bmp.getWidth();
        int h = bmp.getHeight();
        if (w > maxDim || h > maxDim) {
            float ratio = Math.min((float) maxDim / Math.max(1, w), (float) maxDim / Math.max(1, h));
            scaled = Bitmap.createScaledBitmap(bmp, Math.max(1, Math.round(w * ratio)),
                    Math.max(1, Math.round(h * ratio)), true);
        }
        ByteArrayOutputStream baos = new ByteArrayOutputStream();
        scaled.compress(Bitmap.CompressFormat.JPEG, quality, baos);
        if (scaled != bmp) scaled.recycle();
        return baos.toByteArray();
    }

    private static byte[] compressJpegBytes(byte[] rawBytes, int maxDim, int quality) {
        try {
            Bitmap bmp = BitmapFactory.decodeByteArray(rawBytes, 0, rawBytes.length);
            if (bmp == null) return rawBytes;
            byte[] out = compressBitmapToJpeg(bmp, maxDim, quality);
            bmp.recycle();
            return out != null ? out : rawBytes;
        } catch (Throwable ignored) {
            return rawBytes;
        }
    }

    private static JSONObject makeTool(String name, String desc, JSONObject props, String... required) {
        try {
            JSONObject params = new JSONObject();
            params.put("type", "object");
            params.put("properties", props);
            if (required != null && required.length > 0) {
                JSONArray req = new JSONArray();
                for (String r : required) req.put(r);
                params.put("required", req);
            }
            JSONObject fn = new JSONObject();
            fn.put("name", name);
            fn.put("description", desc);
            fn.put("parameters", params);
            JSONObject wrap = new JSONObject();
            wrap.put("type", "function");
            wrap.put("function", fn);
            return wrap;
        } catch (Throwable t) {
            return new JSONObject();
        }
    }

    private static JSONObject prop(String type, String desc) {
        try {
            return new JSONObject().put("type", type).put("description", desc);
        } catch (Throwable t) {
            return new JSONObject();
        }
    }

    public static JSONArray buildOverlayToolSchemas() {
        JSONArray arr = new JSONArray();
        try {
            arr.put(makeTool("phone_open_app", "Launch an installed Android app by name or package.",
                    new JSONObject().put("name", prop("string", "App name like WhatsApp, YouTube, Chrome, Settings")), "name"));
            arr.put(makeTool("phone_list_apps", "List installed launchable Android apps.",
                    new JSONObject().put("filter", prop("string", "Optional search filter"))));
            arr.put(makeTool("phone_call", "Place a phone call by contact name or phone number.",
                    new JSONObject().put("number", prop("string", "Contact name or phone number"))
                            .put("direct", prop("boolean", "True to call directly")), "number"));
            arr.put(makeTool("phone_send_message", "Open SMS or WhatsApp composer with recipient and message.",
                    new JSONObject().put("app", prop("string", "sms or whatsapp"))
                            .put("to", prop("string", "Recipient name or number"))
                            .put("message", prop("string", "Message text")), "message"));
            arr.put(makeTool("phone_flashlight", "Turn phone camera flashlight on or off.",
                    new JSONObject().put("on", prop("boolean", "true for ON, false for OFF")), "on"));
            arr.put(makeTool("phone_volume", "Control phone volume or mute state.",
                    new JSONObject().put("stream", prop("string", "music, ring, alarm, or notification"))
                            .put("percent", prop("integer", "0..100 absolute volume (-1 unchanged)"))
                            .put("delta", prop("integer", "+1 louder, -1 quieter, 0 unchanged"))
                            .put("mute", prop("integer", "1 mute, 2 unmute, 0 unchanged"))));
            arr.put(makeTool("phone_media", "Control phone media playback.",
                    new JSONObject().put("action", prop("string", "play, pause, toggle, next, previous, stop")), "action"));
            arr.put(makeTool("phone_settings", "Open an Android Settings screen.",
                    new JSONObject().put("section", prop("string", "wifi, bluetooth, sound, display, location, battery, accessibility, assistant, main")), "section"));
            arr.put(makeTool("phone_open_url", "Open a URL or Google web search in the phone browser.",
                    new JSONObject().put("url_or_query", prop("string", "URL or search query")), "url_or_query"));
            arr.put(makeTool("phone_alarm_timer", "Set an alarm or countdown timer.",
                    new JSONObject().put("kind", prop("string", "alarm or timer"))
                            .put("hour", prop("integer", "Alarm hour 0..23"))
                            .put("minute", prop("integer", "Alarm minute 0..59"))
                            .put("seconds", prop("integer", "Timer seconds"))
                            .put("message", prop("string", "Optional label")), "kind"));
            arr.put(makeTool("phone_status", "Read phone battery, volume, network, flashlight, and accessibility status.",
                    new JSONObject()));
            arr.put(makeTool("phone_camera_snapshot", "Capture a live photo from the phone's rear or front camera to visually inspect what is in front of the user.",
                    new JSONObject().put("facing", prop("string", "back (default) or front"))));
            arr.put(makeTool("phone_ui_snapshot", "Read clickable/editable elements on the current Android screen with refs [p1], [p2].",
                    new JSONObject()));
            arr.put(makeTool("phone_ui_tap", "Tap a screen element by ref (p1), visible label, or (x,y) coordinates.",
                    new JSONObject().put("target", prop("string", "Ref or label"))
                            .put("x", prop("integer", "Optional X"))
                            .put("y", prop("integer", "Optional Y"))));
            arr.put(makeTool("phone_ui_type", "Type text into a screen text box and optionally submit.",
                    new JSONObject().put("target", prop("string", "Optional ref or label"))
                            .put("text", prop("string", "Text to type"))
                            .put("submit", prop("boolean", "Press Enter/Send after typing")), "text"));
            arr.put(makeTool("phone_ui_scroll", "Scroll the current Android screen.",
                    new JSONObject().put("direction", prop("string", "up, down, left, or right")), "direction"));
            arr.put(makeTool("phone_global_action", "Perform Android global action (back, home, recents, notifications, quick_settings, lock_screen, screenshot).",
                    new JSONObject().put("action", prop("string", "Global action name")), "action"));
            if (sPcOnline) {
                arr.put(makeTool("pc_control", "Toggle connected PC Screen Sharing, Camera Sharing, Hardcore Lock, or Unlock PC.",
                        new JSONObject().put("control", prop("string", "screen, camera, hardcore, or unlock"))
                                .put("enabled", prop("boolean", "true to enable, false to disable")), "control"));
            }
        } catch (Throwable ignored) {}
        return arr;
    }

    public static String executeToolJson(Context ctx, String name, JSONObject args) {
        if (name == null) return "ERR: Empty tool name.";
        JSONObject a = args != null ? args : new JSONObject();
        switch (name) {
            case "phone_open_app": return openApp(ctx, a.optString("name", ""));
            case "phone_list_apps": return listApps(ctx, a.optString("filter", ""));
            case "phone_call": return placeCall(ctx, a.optString("number", ""), a.optBoolean("direct", true));
            case "phone_send_message": return sendMessage(ctx, a.optString("app", "sms"), a.optString("to", ""), a.optString("message", ""));
            case "phone_flashlight": return setFlashlight(ctx, a.optBoolean("on", true));
            case "phone_volume": return setVolume(ctx, a.optString("stream", "music"),
                    a.has("percent") ? a.optInt("percent", -1) : -1, a.optInt("delta", 0), a.optInt("mute", 0));
            case "phone_media": return mediaControl(ctx, a.optString("action", "toggle"));
            case "phone_settings": return openSettings(ctx, a.optString("section", "main"));
            case "phone_open_url": return openUrl(ctx, a.optString("url_or_query", ""));
            case "phone_alarm_timer": return setAlarmOrTimer(ctx, a.optString("kind", "alarm"),
                    a.optInt("hour", 0), a.optInt("minute", 0), a.optInt("seconds", 60), a.optString("message", ""));
            case "phone_status": return deviceStatus(ctx);
            case "phone_camera_snapshot": return captureCameraJpegBase64(ctx, a.optString("facing", "back"));
            case "phone_ui_snapshot": return NexaAccessibilityService.snapshotScreen();
            case "phone_ui_tap": return NexaAccessibilityService.tapTarget(a.optString("target", ""), a.optInt("x", -1), a.optInt("y", -1));
            case "phone_ui_type": return NexaAccessibilityService.typeText(a.optString("target", ""), a.optString("text", ""), a.optBoolean("submit", false));
            case "phone_ui_scroll": return NexaAccessibilityService.scrollScreen(a.optString("direction", "down"));
            case "phone_global_action": return NexaAccessibilityService.performGlobal(a.optString("action", "home"));
            case "pc_control": {
                if (!sPcOnline) return "ERR: PC is not connected.";
                String ctrl = a.optString("control", "").trim().toLowerCase(Locale.ROOT);
                boolean en = a.optBoolean("enabled", true);
                if (!"screen".equals(ctrl) && !"camera".equals(ctrl) && !"hardcore".equals(ctrl) && !"unlock".equals(ctrl)) {
                    return "ERR: Unknown PC control: " + ctrl;
                }
                requestPcControlFromOverlay(ctrl, en);
                return "unlock".equals(ctrl) ? "OK: Sent Unlock PC request."
                        : ("OK: Sent PC " + ctrl + " " + (en ? "ON" : "OFF") + " request.");
            }
            default: return "ERR: Unknown tool " + name;
        }
    }

    public static boolean isAccessibilityEnabled() {
        return NexaAccessibilityService.isConnected();
    }

    private static final class AppMatch {
        final ResolveInfo info;
        final int score;
        AppMatch(ResolveInfo info, int score) {
            this.info = info;
            this.score = score;
        }
    }

    private static AppMatch findBestApp(Context ctx, String query) {
        if (ctx == null || query == null) return null;
        String q = query.trim().toLowerCase(Locale.ROOT);
        if (q.isEmpty()) return null;
        PackageManager pm = ctx.getPackageManager();
        Intent main = new Intent(Intent.ACTION_MAIN, null);
        main.addCategory(Intent.CATEGORY_LAUNCHER);
        List<ResolveInfo> apps = pm.queryIntentActivities(main, 0);

        String[] synonyms = APP_SYNONYMS.get(q);
        ResolveInfo best = null;
        int bestScore = 0;

        for (ResolveInfo ri : apps) {
            String pkg = ri.activityInfo != null ? ri.activityInfo.packageName : "";
            String lbl = ri.loadLabel(pm) != null ? ri.loadLabel(pm).toString().trim() : "";
            String pkgLow = pkg.toLowerCase(Locale.ROOT);
            String lblLow = lbl.toLowerCase(Locale.ROOT);
            int score = 0;
            if (lblLow.equals(q) || pkgLow.equals(q)) score = 100;
            else if (lblLow.startsWith(q)) score = 85;
            else if (lblLow.contains(q) || pkgLow.contains(q)) score = 70;
            if (synonyms != null && score < 95) {
                for (String syn : synonyms) {
                    if (pkgLow.equals(syn)) score = Math.max(score, 98);
                    else if (lblLow.equals(syn)) score = Math.max(score, 92);
                    else if (lblLow.contains(syn) || pkgLow.contains(syn)) score = Math.max(score, 78);
                }
            }
            if (score > bestScore) {
                bestScore = score;
                best = ri;
            }
        }
        return best != null ? new AppMatch(best, bestScore) : null;
    }

    public static boolean hasMatchingApp(Context ctx, String query) {
        try {
            AppMatch m = findBestApp(ctx, query);
            return m != null && m.score >= 70;
        } catch (Throwable t) {
            return false;
        }
    }

    public static String openApp(Context ctx, String query) {
        if (ctx == null) return "ERR: Android context unavailable.";
        String q = query != null ? query.trim() : "";
        if (q.isEmpty()) return "ERR: App name is empty.";
        try {
            AppMatch match = findBestApp(ctx, q);
            if (match == null || match.info == null || match.info.activityInfo == null) {
                return "ERR: Could not find an installed app matching \"" + query + "\".";
            }
            PackageManager pm = ctx.getPackageManager();
            ResolveInfo best = match.info;
            Intent launch = pm.getLaunchIntentForPackage(best.activityInfo.packageName);
            if (launch == null) {
                launch = new Intent(Intent.ACTION_MAIN);
                launch.addCategory(Intent.CATEGORY_LAUNCHER);
                launch.setClassName(best.activityInfo.packageName, best.activityInfo.name);
            }
            launch.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            ctx.startActivity(launch);
            CharSequence shown = best.loadLabel(pm);
            return "OK: Opened " + (shown != null ? shown.toString() : best.activityInfo.packageName) + ".";
        } catch (Throwable t) {
            return "ERR: Could not open \"" + query + "\": " + t.getMessage();
        }
    }

    public static String listApps(Context ctx, String filter) {
        if (ctx == null) return "ERR: Android context unavailable.";
        try {
            PackageManager pm = ctx.getPackageManager();
            Intent main = new Intent(Intent.ACTION_MAIN, null);
            main.addCategory(Intent.CATEGORY_LAUNCHER);
            List<ResolveInfo> apps = pm.queryIntentActivities(main, 0);
            String f = filter != null ? filter.trim().toLowerCase(Locale.ROOT) : "";
            List<String> lines = new ArrayList<>();
            for (ResolveInfo ri : apps) {
                String pkg = ri.activityInfo != null ? ri.activityInfo.packageName : "";
                String lbl = ri.loadLabel(pm) != null ? ri.loadLabel(pm).toString().trim() : pkg;
                if (!f.isEmpty() && !lbl.toLowerCase(Locale.ROOT).contains(f) && !pkg.toLowerCase(Locale.ROOT).contains(f)) {
                    continue;
                }
                lines.add(lbl + " (" + pkg + ")");
            }
            Collections.sort(lines, String.CASE_INSENSITIVE_ORDER);
            if (lines.size() > 80) lines = lines.subList(0, 80);
            return lines.isEmpty() ? "OK: No matching apps found." : ("OK:\n" + String.join("\n", lines));
        } catch (Throwable t) {
            return "ERR: listApps failed: " + t.getMessage();
        }
    }

    private static String lookupContactNumber(Context ctx, String nameQuery) {
        if (ctx == null || nameQuery == null || nameQuery.trim().isEmpty()) return null;
        if (ctx.checkSelfPermission(Manifest.permission.READ_CONTACTS) != PackageManager.PERMISSION_GRANTED) {
            return null;
        }
        String q = nameQuery.trim();
        Cursor c = null;
        try {
            c = ctx.getContentResolver().query(
                    ContactsContract.CommonDataKinds.Phone.CONTENT_URI,
                    new String[]{
                            ContactsContract.CommonDataKinds.Phone.DISPLAY_NAME,
                            ContactsContract.CommonDataKinds.Phone.NUMBER
                    },
                    ContactsContract.CommonDataKinds.Phone.DISPLAY_NAME + " LIKE ?",
                    new String[]{"%" + q + "%"},
                    null);
            if (c != null) {
                String fallback = null;
                while (c.moveToNext()) {
                    String name = c.getString(0);
                    String num = c.getString(1);
                    if (num == null || num.trim().isEmpty()) continue;
                    if (name != null && name.trim().equalsIgnoreCase(q)) return num.trim();
                    if (fallback == null) fallback = num.trim();
                }
                return fallback;
            }
        } catch (Throwable ignored) {
        } finally {
            if (c != null) c.close();
        }
        return null;
    }

    public static String placeCall(Context ctx, String numberOrName, boolean direct) {
        if (ctx == null) return "ERR: Android context unavailable.";
        String raw = numberOrName != null ? numberOrName.trim() : "";
        if (raw.isEmpty()) return "ERR: Phone number or contact name is empty.";
        String resolvedName = null;
        boolean hasLetters = raw.matches(".*[A-Za-z].*");
        if (hasLetters) {
            String found = lookupContactNumber(ctx, raw);
            if (found != null) {
                resolvedName = raw;
                raw = found;
            } else {
                boolean hasContactsPerm = ctx.checkSelfPermission(Manifest.permission.READ_CONTACTS)
                        == PackageManager.PERMISSION_GRANTED;
                if (!hasContactsPerm && ctx instanceof Activity) {
                    ((Activity) ctx).requestPermissions(new String[]{Manifest.permission.READ_CONTACTS}, 4012);
                    return "ERR: Allow Contacts permission so Nexa can look up \"" + raw + "\".";
                }
                return "ERR: Could not find a contact named \"" + raw + "\".";
            }
        }
        StringBuilder cleaned = new StringBuilder();
        for (int i = 0; i < raw.length(); i++) {
            char c = raw.charAt(i);
            if (Character.isDigit(c) || c == '+' || c == '*' || c == '#') cleaned.append(c);
        }
        if (cleaned.length() == 0) return "ERR: Phone number is empty.";
        String label = resolvedName != null ? (resolvedName + " (" + cleaned + ")") : cleaned.toString();
        try {
            boolean hasCallPerm = ctx.checkSelfPermission(Manifest.permission.CALL_PHONE) == PackageManager.PERMISSION_GRANTED;
            if (direct && hasCallPerm) {
                Intent call = new Intent(Intent.ACTION_CALL, Uri.parse("tel:" + cleaned));
                call.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                ctx.startActivity(call);
                return "OK: Calling " + label + ".";
            }
            if (direct && ctx instanceof Activity) {
                ((Activity) ctx).requestPermissions(new String[]{Manifest.permission.CALL_PHONE}, 4011);
            }
            Intent dial = new Intent(Intent.ACTION_DIAL, Uri.parse("tel:" + cleaned));
            dial.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            ctx.startActivity(dial);
            return "OK: Opened dialer for " + label + ".";
        } catch (Throwable t) {
            return "ERR: Could not place call: " + t.getMessage();
        }
    }

    public static String sendMessage(Context ctx, String app, String to, String body) {
        if (ctx == null) return "ERR: Android context unavailable.";
        String kind = app != null ? app.trim().toLowerCase(Locale.ROOT) : "sms";
        String recipient = to != null ? to.trim() : "";
        String msg = body != null ? body.trim() : "";
        if (!recipient.isEmpty() && recipient.matches(".*[A-Za-z].*")) {
            String found = lookupContactNumber(ctx, recipient);
            if (found != null) recipient = found;
        }
        try {
            if ("whatsapp".equals(kind)) {
                StringBuilder digits = new StringBuilder();
                for (int i = 0; i < recipient.length(); i++) {
                    char c = recipient.charAt(i);
                    if (Character.isDigit(c)) digits.append(c);
                }
                String encoded = URLEncoder.encode(msg, StandardCharsets.UTF_8.name());
                Uri uri = digits.length() > 0
                        ? Uri.parse("https://api.whatsapp.com/send?phone=" + digits + "&text=" + encoded)
                        : Uri.parse("https://api.whatsapp.com/send?text=" + encoded);
                Intent intent = new Intent(Intent.ACTION_VIEW, uri);
                intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                ctx.startActivity(intent);
                return "OK: Opened WhatsApp message composer" + (recipient.isEmpty() ? "." : (" for " + recipient + "."));
            }
            Intent sms = new Intent(Intent.ACTION_SENDTO, Uri.parse("smsto:" + Uri.encode(recipient)));
            sms.putExtra("sms_body", msg);
            sms.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            ctx.startActivity(sms);
            return "OK: Opened SMS composer" + (recipient.isEmpty() ? "." : (" for " + recipient + "."));
        } catch (Throwable t) {
            return "ERR: Could not open messaging app: " + t.getMessage();
        }
    }

    public static String setFlashlight(Context ctx, boolean on) {
        if (ctx == null) return "ERR: Android context unavailable.";
        try {
            CameraManager cm = (CameraManager) ctx.getSystemService(Context.CAMERA_SERVICE);
            if (cm == null) return "ERR: Camera service unavailable.";
            String chosen = null;
            for (String id : cm.getCameraIdList()) {
                CameraCharacteristics cc = cm.getCameraCharacteristics(id);
                Boolean hasFlash = cc.get(CameraCharacteristics.FLASH_INFO_AVAILABLE);
                Integer facing = cc.get(CameraCharacteristics.LENS_FACING);
                if (Boolean.TRUE.equals(hasFlash)) {
                    chosen = id;
                    if (facing != null && facing == CameraCharacteristics.LENS_FACING_BACK) break;
                }
            }
            if (chosen == null) return "ERR: No camera flashlight found on this device.";
            cm.setTorchMode(chosen, on);
            sTorchOn = on;
            return on ? "OK: Flashlight turned ON." : "OK: Flashlight turned OFF.";
        } catch (Throwable t) {
            return "ERR: Flashlight error: " + t.getMessage();
        }
    }

    public static String setVolume(Context ctx, String stream, int percent, int deltaDir, int muteMode) {
        if (ctx == null) return "ERR: Android context unavailable.";
        try {
            AudioManager am = (AudioManager) ctx.getSystemService(Context.AUDIO_SERVICE);
            if (am == null) return "ERR: Audio service unavailable.";
            String st = stream != null ? stream.trim().toLowerCase(Locale.ROOT) : "music";
            int type = AudioManager.STREAM_MUSIC;
            if ("ring".equals(st) || "ringer".equals(st)) type = AudioManager.STREAM_RING;
            else if ("alarm".equals(st)) type = AudioManager.STREAM_ALARM;
            else if ("notification".equals(st)) type = AudioManager.STREAM_NOTIFICATION;
            else if ("call".equals(st)) type = AudioManager.STREAM_VOICE_CALL;

            int max = Math.max(1, am.getStreamMaxVolume(type));
            if (muteMode == 1) {
                am.adjustStreamVolume(type, AudioManager.ADJUST_MUTE, AudioManager.FLAG_SHOW_UI);
                return "OK: Muted " + st + " audio.";
            } else if (muteMode == 2) {
                am.adjustStreamVolume(type, AudioManager.ADJUST_UNMUTE, AudioManager.FLAG_SHOW_UI);
                return "OK: Unmuted " + st + " audio.";
            } else if (percent >= 0) {
                int clamped = Math.max(0, Math.min(100, percent));
                int index = Math.round((clamped / 100.0f) * max);
                am.setStreamVolume(type, index, AudioManager.FLAG_SHOW_UI);
            } else if (deltaDir != 0) {
                int step = Math.max(1, Math.round(max * 0.15f));
                int cur = am.getStreamVolume(type);
                int next = Math.max(0, Math.min(max, cur + (deltaDir > 0 ? step : -step)));
                am.setStreamVolume(type, next, AudioManager.FLAG_SHOW_UI);
            }
            int nowPct = Math.round((am.getStreamVolume(type) * 100.0f) / max);
            return "OK: " + st + " volume is now " + nowPct + "%.";
        } catch (Throwable t) {
            return "ERR: Volume adjustment failed: " + t.getMessage();
        }
    }

    public static String mediaControl(Context ctx, String action) {
        if (ctx == null) return "ERR: Android context unavailable.";
        try {
            AudioManager am = (AudioManager) ctx.getSystemService(Context.AUDIO_SERVICE);
            if (am == null) return "ERR: Audio service unavailable.";
            String a = action != null ? action.trim().toLowerCase(Locale.ROOT) : "toggle";
            int key;
            switch (a) {
                case "play": key = KeyEvent.KEYCODE_MEDIA_PLAY; break;
                case "pause": key = KeyEvent.KEYCODE_MEDIA_PAUSE; break;
                case "next": key = KeyEvent.KEYCODE_MEDIA_NEXT; break;
                case "previous":
                case "prev": key = KeyEvent.KEYCODE_MEDIA_PREVIOUS; break;
                case "stop": key = KeyEvent.KEYCODE_MEDIA_STOP; break;
                default: key = KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE; break;
            }
            long now = SystemClock.uptimeMillis();
            am.dispatchMediaKeyEvent(new KeyEvent(now, now, KeyEvent.ACTION_DOWN, key, 0));
            am.dispatchMediaKeyEvent(new KeyEvent(now, now, KeyEvent.ACTION_UP, key, 0));
            return "OK: Media action \"" + a + "\" dispatched.";
        } catch (Throwable t) {
            return "ERR: Media control failed: " + t.getMessage();
        }
    }

    public static String openSettings(Context ctx, String section) {
        if (ctx == null) return "ERR: Android context unavailable.";
        String s = section != null ? section.trim().toLowerCase(Locale.ROOT) : "main";
        String action;
        switch (s) {
            case "wifi":
            case "wi-fi":
            case "internet":
                action = Build.VERSION.SDK_INT >= 29 ? Settings.Panel.ACTION_INTERNET_CONNECTIVITY : Settings.ACTION_WIFI_SETTINGS;
                break;
            case "bluetooth": action = Settings.ACTION_BLUETOOTH_SETTINGS; break;
            case "sound":
            case "volume": action = Settings.ACTION_SOUND_SETTINGS; break;
            case "display":
            case "brightness": action = Settings.ACTION_DISPLAY_SETTINGS; break;
            case "location":
            case "gps": action = Settings.ACTION_LOCATION_SOURCE_SETTINGS; break;
            case "battery": action = Settings.ACTION_BATTERY_SAVER_SETTINGS; break;
            case "accessibility": action = Settings.ACTION_ACCESSIBILITY_SETTINGS; break;
            case "assistant":
            case "default_assistant":
            case "voice_input": action = Settings.ACTION_VOICE_INPUT_SETTINGS; break;
            default: action = Settings.ACTION_SETTINGS; break;
        }
        try {
            Intent intent = new Intent(action);
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            ctx.startActivity(intent);
            return "OK: Opened " + s + " settings.";
        } catch (Throwable first) {
            try {
                Intent fallback = new Intent(
                        ("assistant".equals(s) || "default_assistant".equals(s))
                                ? Settings.ACTION_MANAGE_DEFAULT_APPS_SETTINGS
                                : Settings.ACTION_SETTINGS);
                fallback.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                ctx.startActivity(fallback);
                return "OK: Opened Android Settings.";
            } catch (Throwable t) {
                return "ERR: Could not open settings: " + t.getMessage();
            }
        }
    }

    public static String openUrl(Context ctx, String urlOrQuery) {
        if (ctx == null) return "ERR: Android context unavailable.";
        String raw = urlOrQuery != null ? urlOrQuery.trim() : "";
        if (raw.isEmpty()) return "ERR: URL or search query is empty.";
        try {
            String target = raw;
            if (!target.startsWith("http://") && !target.startsWith("https://")) {
                if (target.contains(".") && !target.contains(" ")) {
                    target = "https://" + target;
                } else {
                    target = "https://www.google.com/search?q=" + URLEncoder.encode(target, StandardCharsets.UTF_8.name());
                }
            }
            Intent intent = new Intent(Intent.ACTION_VIEW, Uri.parse(target));
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            ctx.startActivity(intent);
            return "OK: Opened " + target;
        } catch (Throwable t) {
            return "ERR: Could not open URL: " + t.getMessage();
        }
    }

    public static String setAlarmOrTimer(Context ctx, String kind, int hour, int minute, int seconds, String message) {
        if (ctx == null) return "ERR: Android context unavailable.";
        String k = kind != null ? kind.trim().toLowerCase(Locale.ROOT) : "alarm";
        try {
            if ("timer".equals(k)) {
                Intent intent = new Intent(AlarmClock.ACTION_SET_TIMER);
                intent.putExtra(AlarmClock.EXTRA_LENGTH, Math.max(1, seconds));
                if (message != null && !message.trim().isEmpty()) {
                    intent.putExtra(AlarmClock.EXTRA_MESSAGE, message.trim());
                }
                intent.putExtra(AlarmClock.EXTRA_SKIP_UI, true);
                intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                ctx.startActivity(intent);
                return "OK: Set timer for " + Math.max(1, seconds) + " seconds.";
            }
            Intent intent = new Intent(AlarmClock.ACTION_SET_ALARM);
            intent.putExtra(AlarmClock.EXTRA_HOUR, Math.max(0, Math.min(23, hour)));
            intent.putExtra(AlarmClock.EXTRA_MINUTES, Math.max(0, Math.min(59, minute)));
            if (message != null && !message.trim().isEmpty()) {
                intent.putExtra(AlarmClock.EXTRA_MESSAGE, message.trim());
            }
            intent.putExtra(AlarmClock.EXTRA_SKIP_UI, true);
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            ctx.startActivity(intent);
            return String.format(Locale.US, "OK: Set alarm for %02d:%02d.", Math.max(0, Math.min(23, hour)),
                    Math.max(0, Math.min(59, minute)));
        } catch (Throwable t) {
            return "ERR: Could not set " + k + ": " + t.getMessage();
        }
    }

    public static String deviceStatus(Context ctx) {
        if (ctx == null) return "ERR: Android context unavailable.";
        try {
            BatteryManager bm = (BatteryManager) ctx.getSystemService(Context.BATTERY_SERVICE);
            int battery = bm != null ? bm.getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY) : -1;
            boolean charging = bm != null && bm.isCharging();
            AudioManager am = (AudioManager) ctx.getSystemService(Context.AUDIO_SERVICE);
            int mediaPct = -1;
            if (am != null) {
                int max = Math.max(1, am.getStreamMaxVolume(AudioManager.STREAM_MUSIC));
                mediaPct = Math.round((am.getStreamVolume(AudioManager.STREAM_MUSIC) * 100.0f) / max);
            }
            String net = "offline";
            ConnectivityManager cm = (ConnectivityManager) ctx.getSystemService(Context.CONNECTIVITY_SERVICE);
            if (cm != null) {
                Network active = cm.getActiveNetwork();
                NetworkCapabilities caps = active != null ? cm.getNetworkCapabilities(active) : null;
                if (caps != null) {
                    if (caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)) net = "Wi-Fi";
                    else if (caps.hasTransport(NetworkCapabilities.TRANSPORT_CELLULAR)) net = "Mobile Data";
                    else net = "Connected";
                }
            }
            return "OK: Device=" + Build.MANUFACTURER + " " + Build.MODEL
                    + " (Android " + Build.VERSION.RELEASE + ")"
                    + ", Battery=" + battery + "%" + (charging ? " (charging)" : "")
                    + ", MediaVolume=" + mediaPct + "%"
                    + ", Network=" + net
                    + ", Flashlight=" + (sTorchOn ? "ON" : "OFF")
                    + ", ScreenControl=" + (NexaAccessibilityService.isConnected() ? "ON" : "OFF");
        } catch (Throwable t) {
            return "ERR: Status check failed: " + t.getMessage();
        }
    }

    /**
     * Resolves an external system RecognitionService (never org.nexa.phone itself) so that even
     * when Nexa holds the system VoiceInteractionService role, SpeechRecognizer uses Google/system
     * speech recognition cleanly without recursing into NexaRecognitionService.
     */
    public static ComponentName findExternalRecognizerComponent(Context ctx) {
        if (ctx == null) return null;
        try {
            PackageManager pm = ctx.getPackageManager();
            String selfPkg = ctx.getPackageName();
            List<ResolveInfo> services = pm.queryIntentServices(new Intent(RecognitionService.SERVICE_INTERFACE), 0);
            if (services == null || services.isEmpty()) return null;
            ComponentName best = null;
            int bestRank = -1;
            for (ResolveInfo ri : services) {
                if (ri.serviceInfo == null) continue;
                String pkg = ri.serviceInfo.packageName;
                if (pkg == null || pkg.equals(selfPkg)) continue;
                int rank = 10;
                if ("com.google.android.tts".equals(pkg)) rank = 100;
                else if ("com.google.android.as".equals(pkg)) rank = 95;
                else if ("com.google.android.googlequicksearchbox".equals(pkg)) rank = 90;
                if (rank > bestRank) {
                    bestRank = rank;
                    best = new ComponentName(pkg, ri.serviceInfo.name);
                }
            }
            return best;
        } catch (Throwable t) {
            return null;
        }
    }

    public static SpeechRecognizer createSystemSpeechRecognizer(Context ctx) {
        if (ctx == null) return null;
        ComponentName ext = findExternalRecognizerComponent(ctx);
        if (ext != null) {
            return SpeechRecognizer.createSpeechRecognizer(ctx, ext);
        }
        return SpeechRecognizer.createSpeechRecognizer(ctx);
    }

    public static boolean isSpeechRecognitionAvailable(Context ctx) {
        try {
            return ctx != null && (findExternalRecognizerComponent(ctx) != null || SpeechRecognizer.isRecognitionAvailable(ctx));
        } catch (Throwable t) {
            return false;
        }
    }

    public static String startSpeechRecognition(Context ctx, String languageTag) {
        if (ctx == null) return "ERR: Android context unavailable.";
        if (!isSpeechRecognitionAvailable(ctx)) return "ERR: On-device speech recognition is unavailable.";
        final Context appCtx = ctx.getApplicationContext() != null ? ctx.getApplicationContext() : ctx;
        sMainHandler.post(() -> {
            try {
                if (sRecognizer != null) {
                    sRecognizer.destroy();
                    sRecognizer = null;
                }
                sRecognizer = createSystemSpeechRecognizer(appCtx);
                if (sRecognizer == null) {
                    sListening = false;
                    pushEvent("stt_error", "text", "Could not create speech recognizer.");
                    return;
                }
                sRecognizer.setRecognitionListener(new RecognitionListener() {
                    @Override public void onReadyForSpeech(Bundle params) {
                        sListening = true;
                        pushEvent("stt_ready", null, null);
                    }
                    @Override public void onBeginningOfSpeech() {}
                    @Override public void onRmsChanged(float rmsdB) {
                        try {
                            double norm = Math.max(0.0, Math.min(1.0, (rmsdB + 2.0) / 12.0));
                            JSONObject o = new JSONObject();
                            o.put("type", "stt_rms");
                            o.put("level", norm);
                            sEvents.add(o);
                        } catch (Throwable ignored) {}
                    }
                    @Override public void onBufferReceived(byte[] buffer) {}
                    @Override public void onEndOfSpeech() {
                        sListening = false;
                    }
                    @Override public void onError(int error) {
                        sListening = false;
                        pushEvent("stt_error", "text", "Speech recognition error (" + error + ")");
                    }
                    @Override public void onResults(Bundle results) {
                        sListening = false;
                        ArrayList<String> list = results != null
                                ? results.getStringArrayList(SpeechRecognizer.RESULTS_RECOGNITION) : null;
                        String text = (list != null && !list.isEmpty()) ? list.get(0) : "";
                        pushEvent("stt_final", "text", text);
                    }
                    @Override public void onPartialResults(Bundle partialResults) {
                        ArrayList<String> list = partialResults != null
                                ? partialResults.getStringArrayList(SpeechRecognizer.RESULTS_RECOGNITION) : null;
                        if (list != null && !list.isEmpty() && list.get(0) != null && !list.get(0).isEmpty()) {
                            pushEvent("stt_partial", "text", list.get(0));
                        }
                    }
                    @Override public void onEvent(int eventType, Bundle params) {}
                });
                Intent intent = new Intent(RecognizerIntent.ACTION_RECOGNIZE_SPEECH);
                intent.putExtra(RecognizerIntent.EXTRA_LANGUAGE_MODEL, RecognizerIntent.LANGUAGE_MODEL_FREE_FORM);
                intent.putExtra(RecognizerIntent.EXTRA_PARTIAL_RESULTS, true);
                intent.putExtra(RecognizerIntent.EXTRA_MAX_RESULTS, 1);
                if (languageTag != null && !languageTag.trim().isEmpty()) {
                    intent.putExtra(RecognizerIntent.EXTRA_LANGUAGE, languageTag.trim());
                }
                sRecognizer.startListening(intent);
            } catch (Throwable t) {
                sListening = false;
                pushEvent("stt_error", "text", "Voice start failed: " + t.getMessage());
            }
        });
        return "OK: Listening started.";
    }

    public static void stopSpeechRecognition(Context ctx) {
        sListening = false;
        sMainHandler.post(() -> {
            try {
                if (sRecognizer != null) sRecognizer.stopListening();
            } catch (Throwable ignored) {}
        });
    }

    public static boolean isListening() {
        return sListening;
    }

    /**
     * Fast on-device voice/text command executor used directly by NexaVoiceInteractionSession's
     * Gemini-style floating overlay (supports English + Roman Urdu / Hinglish).
     * Returns null when the prompt is not a direct fast command (so AI or PC handles it).
     * Prefixes launch results with "OK_LAUNCH:" so the floating sheet can auto-dismiss cleanly.
     */
    public static String executeFastVoiceCommand(Context ctx, String rawText) {
        if (ctx == null || rawText == null) return null;
        String cmd = rawText.trim()
                .replaceAll("(?i)^(?:(?:hey|ok|okay|hi)\\s+)?(?:nexa\\s*,?\\s+)?(?:please\\s+|can\\s+you\\s+|could\\s+you\\s+)?", "")
                .replaceAll("(?i)\\s+(?:on|in|from)\\s+(?:my|this|the)\\s+(?:phone|mobile|android|device)\\b", "")
                .replaceAll("[.!?]+$", "")
                .trim();
        if (cmd.isEmpty()) return null;
        String norm = cmd.toLowerCase(Locale.ROOT);

        // PC Screen Sharing / Camera Sharing / Hardcore Lock direct voice controls when PC is online
        if (sPcOnline) {
            if (norm.matches("(?:unlock\\s+(?:my\\s+|the\\s+)?pc)")) {
                requestPcControlFromOverlay("unlock", false);
                return "OK: Unlocking your PC.";
            }
            Matcher mPcCtrl = Pattern.compile("^(turn\\s+on|enable|start|share|turn\\s+off|disable|stop|unshare)\\s+(?:the\\s+|my\\s+)?(?:pc\\s+)?(screen\\s+shar(?:e|ing)|pc\\s+screen|camera\\s+shar(?:e|ing)|pc\\s+camera|hardcore(?:\\s+(?:mode|lock))?)$").matcher(norm);
            if (mPcCtrl.matches()) {
                String verb = mPcCtrl.group(1);
                String tgt = mPcCtrl.group(2);
                boolean on = verb.startsWith("turn on") || "enable".equals(verb) || "start".equals(verb) || "share".equals(verb);
                String ctrl = tgt.contains("screen") ? "screen" : (tgt.contains("camera") ? "camera" : "hardcore");
                requestPcControlFromOverlay(ctrl, on);
                return "OK: PC " + ctrl + " turned " + (on ? "ON" : "OFF") + ".";
            }
        }
        if (norm.matches(".*\\b(?:on|in|from)\\s+(?:my|the)\\s+(?:pc|computer|laptop|desktop)\\b.*")
                || norm.matches(".*\\b(?:screen|camera)\\s+shar(?:e|ing)\\b.*")
                || norm.matches(".*\\bhardcore\\s*(?:mode|lock)?\\b.*")
                || norm.matches(".*\\b(?:unlock|lock)\\s+(?:my\\s+|the\\s+)?pc\\b.*")) {
            return null;
        }

        // Flashlight / Torch (English + Roman Urdu)
        if (norm.matches("(?:(?:turn|switch)\\s+on\\s+(?:the\\s+)?(?:flashlight|torch)|(?:turn|switch)\\s+(?:the\\s+)?(?:flashlight|torch)\\s+on|(?:flashlight|torch)\\s+(?:on|on\\s+karo|jalao|jalo|chala\\s+do|start\\s+karo))")) {
            return setFlashlight(ctx, true);
        }
        if (norm.matches("(?:(?:turn|switch)\\s+off\\s+(?:the\\s+)?(?:flashlight|torch)|(?:turn|switch)\\s+(?:the\\s+)?(?:flashlight|torch)\\s+off|(?:flashlight|torch)\\s+(?:off|off\\s+karo|band\\s+karo|bujhao))")) {
            return setFlashlight(ctx, false);
        }

        // Settings shortcuts
        Matcher mSettings = Pattern.compile("^(?:open|show|go\\s+to)\\s+(?:the\\s+)?(wi-?fi|internet|bluetooth|sound|volume|display|brightness|location|gps|battery|accessibility|assistant|default\\s+assistant|settings)(?:\\s+settings)?$").matcher(norm);
        if (mSettings.matches()) {
            String sec = mSettings.group(1).replace("default assistant", "assistant");
            String res = openSettings(ctx, "settings".equals(sec) ? "main" : sec);
            return res.startsWith("OK:") ? "OK_LAUNCH:" + res.substring(3).trim() : res;
        }

        // Volume & Mute (English + Roman Urdu)
        if (norm.matches("(?:mute|mute\\s+(?:audio|sound|volume|phone)|volume\\s+mute\\s+karo|awaz\\s+band\\s+karo)")) {
            return setVolume(ctx, "music", -1, 0, 1);
        }
        if (norm.matches("(?:unmute|unmute\\s+(?:audio|sound|volume|phone)|awaz\\s+kholo)")) {
            return setVolume(ctx, "music", -1, 0, 2);
        }
        if (norm.matches("(?:volume\\s+up|increase\\s+volume|turn\\s+(?:up\\s+(?:the\\s+)?volume|(?:the\\s+)?volume\\s+up)|volume\\s+(?:barhao|zyada\\s+karo|up\\s+karo)|awaz\\s+barhao)")) {
            return setVolume(ctx, "music", -1, 1, 0);
        }
        if (norm.matches("(?:volume\\s+down|decrease\\s+volume|lower\\s+volume|turn\\s+(?:down\\s+(?:the\\s+)?volume|(?:the\\s+)?volume\\s+down)|volume\\s+(?:kam\\s+karo|down\\s+karo)|awaz\\s+kam\\s+karo)")) {
            return setVolume(ctx, "music", -1, -1, 0);
        }
        Matcher mVolPct = Pattern.compile("^(?:set\\s+)?(?:the\\s+)?(ring|ringer|alarm|notification|media|music)?\\s*volume\\s+(?:to\\s+)?(\\d{1,3})\\s*%?$").matcher(norm);
        if (mVolPct.matches()) {
            String st = mVolPct.group(1) != null ? mVolPct.group(1) : "music";
            return setVolume(ctx, st, Integer.parseInt(mVolPct.group(2)), 0, 0);
        }

        // Media controls
        if (norm.matches("(?:pause|pause\\s+(?:music|media|song|video)|rok\\s+do|roko)")) return mediaControl(ctx, "pause");
        if (norm.matches("(?:play|resume|play\\s+(?:music|media|song|video)|chalao)")) return mediaControl(ctx, "play");
        if (norm.matches("(?:next\\s+(?:song|track|video)|skip\\s+(?:song|track)|agla\\s+gana)")) return mediaControl(ctx, "next");
        if (norm.matches("(?:previous\\s+(?:song|track|video)|last\\s+(?:song|track)|pichla\\s+gana)")) return mediaControl(ctx, "previous");

        // Battery / Status
        if (norm.matches("(?:(?:what(?:'s|\\s+is)\\s+(?:my\\s+)?)?(?:phone\\s+)?(?:battery|battery\\s+level|phone\\s+status|device\\s+status)|battery\\s+kitni\\s+hai)")) {
            return deviceStatus(ctx);
        }

        // Alarm / Timer
        Matcher mTimer = Pattern.compile("^(?:set\\s+(?:a\\s+)?)?timer\\s+(?:for\\s+)?(\\d+)\\s*(seconds?|secs?|s|minutes?|mins?|m|hours?|hrs?|h)$").matcher(norm);
        if (mTimer.matches()) {
            int val = Integer.parseInt(mTimer.group(1));
            String u = mTimer.group(2);
            int secs = u.startsWith("h") ? val * 3600 : (u.startsWith("m") ? val * 60 : val);
            return setAlarmOrTimer(ctx, "timer", 0, 0, secs, "");
        }
        Matcher mAlarm = Pattern.compile("^(?:set\\s+(?:an?\\s+)?)?alarm\\s+(?:for\\s+|at\\s+)?(\\d{1,2})(?::(\\d{2}))?\\s*(am|pm)?$").matcher(norm);
        if (mAlarm.matches()) {
            int h = Integer.parseInt(mAlarm.group(1));
            int min = mAlarm.group(2) != null ? Integer.parseInt(mAlarm.group(2)) : 0;
            String ap = mAlarm.group(3);
            if ("pm".equals(ap) && h < 12) h += 12;
            if ("am".equals(ap) && h == 12) h = 0;
            return setAlarmOrTimer(ctx, "alarm", h, min, 0, "");
        }

        // Global navigation & Accessibility screen control (English + Roman Urdu)
        if (norm.matches("(?:go\\s+back|navigate\\s+back|press\\s+back|back\\s+jao|peeche\\s+jao)")) {
            return NexaAccessibilityService.performGlobal("back");
        }
        if (norm.matches("(?:go\\s+home|home\\s+screen|go\\s+to\\s+home|home\\s+jao)")) {
            String r = NexaAccessibilityService.performGlobal("home");
            return r.startsWith("OK:") ? "OK_LAUNCH:" + r.substring(3).trim() : r;
        }
        if (norm.matches("(?:open\\s+notifications?|show\\s+notifications?|notifications?\\s+kholo)")) {
            return NexaAccessibilityService.performGlobal("notifications");
        }
        if (norm.matches("(?:take\\s+(?:a\\s+)?screenshot|screenshot\\s+lo)")) {
            return NexaAccessibilityService.performGlobal("screenshot");
        }
        if (norm.matches("(?:scroll\\s+down|swipe\\s+down|neeche\\s+scroll\\s+karo|niche\\s+karo)")) {
            return NexaAccessibilityService.scrollScreen("down");
        }
        if (norm.matches("(?:scroll\\s+up|swipe\\s+up|upar\\s+scroll\\s+karo|upar\\s+karo)")) {
            return NexaAccessibilityService.scrollScreen("up");
        }
        Matcher mTap = Pattern.compile("^(?:tap|click|press)\\s+(?:on\\s+)?(.+)$", Pattern.CASE_INSENSITIVE).matcher(cmd);
        if (mTap.matches()) {
            return NexaAccessibilityService.tapTarget(mTap.group(1).trim(), -1, -1);
        }
        Matcher mType = Pattern.compile("^type\\s+(.+)$", Pattern.CASE_INSENSITIVE).matcher(cmd);
        if (mType.matches()) {
            return NexaAccessibilityService.typeText("", mType.group(1).trim(), false);
        }

        // Call (number or contact name, English + Roman Urdu)
        Matcher mCall = Pattern.compile("^(?:call|dial|phone)\\s+(.+)$", Pattern.CASE_INSENSITIVE).matcher(cmd);
        if (mCall.matches()) {
            String r = placeCall(ctx, mCall.group(1).trim(), true);
            return r.startsWith("OK:") ? "OK_LAUNCH:" + r.substring(3).trim() : r;
        }
        Matcher mCallUrdu = Pattern.compile("^(.+?)\\s+ko\\s+call\\s+(?:karo|lagao)$", Pattern.CASE_INSENSITIVE).matcher(cmd);
        if (mCallUrdu.matches()) {
            String r = placeCall(ctx, mCallUrdu.group(1).trim(), true);
            return r.startsWith("OK:") ? "OK_LAUNCH:" + r.substring(3).trim() : r;
        }

        // WhatsApp / SMS
        Matcher mMsg = Pattern.compile("^(?:send\\s+(?:a\\s+)?)?(whatsapp|sms|text|message)\\s+(?:message\\s+)?to\\s+(.+?)\\s+(?:saying|that|:)\\s+(.+)$", Pattern.CASE_INSENSITIVE).matcher(cmd);
        if (mMsg.matches()) {
            String app = "whatsapp".equalsIgnoreCase(mMsg.group(1)) ? "whatsapp" : "sms";
            String r = sendMessage(ctx, app, mMsg.group(2).trim(), mMsg.group(3).trim());
            return r.startsWith("OK:") ? "OK_LAUNCH:" + r.substring(3).trim() : r;
        }

        // Web search
        Matcher mSearch = Pattern.compile("^(?:search(?:\\s+google)?(?:\\s+for)?|google)\\s+(.+)$", Pattern.CASE_INSENSITIVE).matcher(cmd);
        if (mSearch.matches()) {
            String r = openUrl(ctx, mSearch.group(1).trim());
            return r.startsWith("OK:") ? "OK_LAUNCH:" + r.substring(3).trim() : r;
        }

        // Open / launch app (English + Roman Urdu)
        Matcher mOpen = Pattern.compile("^(?:open|launch|start)\\s+(?:the\\s+)?(.+?)(?:\\s+app)?$", Pattern.CASE_INSENSITIVE).matcher(cmd);
        if (mOpen.matches()) {
            String target = mOpen.group(1).trim();
            if (hasMatchingApp(ctx, target)) {
                String r = openApp(ctx, target);
                return r.startsWith("OK:") ? "OK_LAUNCH:" + r.substring(3).trim() : r;
            }
        }
        Matcher mOpenUrdu = Pattern.compile("^(.+?)\\s+(?:kholo|khol\\s+do|open\\s+karo|chala\\s+do|chalao|start\\s+karo)$", Pattern.CASE_INSENSITIVE).matcher(cmd);
        if (mOpenUrdu.matches()) {
            String target = mOpenUrdu.group(1).trim();
            if (hasMatchingApp(ctx, target)) {
                String r = openApp(ctx, target);
                return r.startsWith("OK:") ? "OK_LAUNCH:" + r.substring(3).trim() : r;
            }
        }

        return null;
    }

    private static String cleanForSpeech(String text) {
        if (text == null) return "";
        return text.replaceAll("[`*_#]+", " ").replaceAll("\\s+", " ").trim();
    }

    public static void speakText(Context ctx, String text) {
        if (ctx == null) return;
        String clean = cleanForSpeech(text);
        if (clean.isEmpty()) return;
        try {
            if (sTts == null) {
                sPendingSpeech = clean;
                Context appCtx = ctx.getApplicationContext();
                sTts = new TextToSpeech(appCtx, status -> {
                    if (status == TextToSpeech.SUCCESS && sTts != null) {
                        sTts.setLanguage(Locale.getDefault());
                        sTts.setOnUtteranceProgressListener(new UtteranceProgressListener() {
                            @Override public void onStart(String utteranceId) { sSpeaking = true; }
                            @Override public void onDone(String utteranceId) {
                                sSpeaking = false;
                                pushEvent("tts_done", null, null);
                                Runnable cb = sTtsDoneListener;
                                if (cb != null) sMainHandler.post(cb);
                            }
                            @Override
                            @SuppressWarnings("deprecation")
                            public void onError(String utteranceId) {
                                sSpeaking = false;
                                pushEvent("tts_done", null, null);
                                Runnable cb = sTtsDoneListener;
                                if (cb != null) sMainHandler.post(cb);
                            }
                            @Override public void onError(String utteranceId, int errorCode) {
                                sSpeaking = false;
                                pushEvent("tts_done", null, null);
                                Runnable cb = sTtsDoneListener;
                                if (cb != null) sMainHandler.post(cb);
                            }
                        });
                        sTtsReady = true;
                        String pending = sPendingSpeech;
                        sPendingSpeech = null;
                        if (pending != null && !pending.isEmpty()) {
                            sSpeaking = true;
                            sTts.speak(pending, TextToSpeech.QUEUE_FLUSH, null, "nexa_" + System.currentTimeMillis());
                        }
                    }
                });
            } else if (sTtsReady) {
                sSpeaking = true;
                sTts.speak(clean, TextToSpeech.QUEUE_FLUSH, null, "nexa_" + System.currentTimeMillis());
            } else {
                sPendingSpeech = clean;
            }
        } catch (Throwable ignored) {
            sSpeaking = false;
        }
    }

    public static void stopSpeaking() {
        sPendingSpeech = null;
        sSpeaking = false;
        try {
            if (sTts != null) sTts.stop();
        } catch (Throwable ignored) {}
    }

    public static boolean isSpeaking() {
        return sSpeaking;
    }
}
