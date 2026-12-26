package org.nexa.phone;

import android.accessibilityservice.AccessibilityService;
import android.accessibilityservice.GestureDescription;
import android.graphics.Bitmap;
import android.graphics.ColorSpace;
import android.graphics.Path;
import android.graphics.Rect;
import android.hardware.HardwareBuffer;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.Display;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityNodeInfo;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.util.ArrayDeque;
import java.util.Deque;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.Executor;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicReference;

/**
 * Full-Android device control AccessibilityService:
 * - Reads live foreground window interactive UI tree as ref-indexed JSON (a1, a2, ...)
 *   while strictly omitting/redacting isPassword() node text.
 * - Executes real gestures (tap, long-press, swipe/scroll) and Accessibility actions
 *   (click, setText, IME enter, global Home/Back/Recents/Notifications/QuickSettings/Lock/Screenshot/Power).
 * - On Android 11+ (API 30+), captures real screen JPEGs via AccessibilityService.takeScreenshot.
 */
public class NexaAccessibilityService extends AccessibilityService {
    private static final String TAG = "NexaAccessibility";
    private static final int MAX_SNAPSHOT_NODES = 120;
    private static final int MAX_TREE_DEPTH = 24;
    private static final long GESTURE_TIMEOUT_MS = 3500L;
    private static final long SCREENSHOT_TIMEOUT_MS = 4500L;

    private static volatile NexaAccessibilityService sInstance = null;
    private static final Map<String, RefEntry> LAST_REFS = new ConcurrentHashMap<>();
    private static final Executor SCREENSHOT_EXECUTOR = Executors.newSingleThreadExecutor();

    private static final class RefEntry {
        final String ref;
        final Rect bounds;
        final String text;
        final String desc;
        final boolean clickable;
        final boolean editable;
        final boolean password;

        RefEntry(String ref, Rect bounds, String text, String desc,
                 boolean clickable, boolean editable, boolean password) {
            this.ref = ref;
            this.bounds = new Rect(bounds);
            this.text = text;
            this.desc = desc;
            this.clickable = clickable;
            this.editable = editable;
            this.password = password;
        }
    }

    @Override
    protected void onServiceConnected() {
        super.onServiceConnected();
        sInstance = this;
        NexaNativeBridge.setAppContext(getApplicationContext());
        NexaNativeBridge.notifyAccessibilityState(true);
        Log.i(TAG, "NexaAccessibilityService connected");
    }

    @Override
    public void onAccessibilityEvent(AccessibilityEvent event) {
        // Live snapshots are pulled on-demand to keep idle CPU & battery impact at 0%.
    }

    @Override
    public void onInterrupt() {
        // Nothing continuous to interrupt.
    }

    @Override
    public boolean onUnbind(android.content.Intent intent) {
        if (sInstance == this) {
            sInstance = null;
        }
        LAST_REFS.clear();
        NexaNativeBridge.notifyAccessibilityState(false);
        return super.onUnbind(intent);
    }

    @Override
    public void onDestroy() {
        if (sInstance == this) {
            sInstance = null;
        }
        LAST_REFS.clear();
        NexaNativeBridge.notifyAccessibilityState(false);
        super.onDestroy();
    }

    public static boolean isRunning() {
        return sInstance != null;
    }

    // ---- JNI entry points called from C++ PhoneDeviceBridge ----

    public static String captureScreenSnapshotJson() {
        NexaAccessibilityService svc = sInstance;
        if (svc == null) {
            return errorJson("Full Android Control (Accessibility Service) is not enabled. Enable Nexa in Android Accessibility Settings.");
        }
        return svc.buildSnapshotJson();
    }

    public static String performTap(int x, int y, String ref, String text, boolean longPress) {
        NexaAccessibilityService svc = sInstance;
        if (svc == null) {
            return errorJson("Full Android Control (Accessibility Service) is not enabled.");
        }
        return svc.doTap(x, y, ref, text, longPress);
    }

    public static String performSwipe(String direction, int x1, int y1, int x2, int y2, int durationMs) {
        NexaAccessibilityService svc = sInstance;
        if (svc == null) {
            return errorJson("Full Android Control (Accessibility Service) is not enabled.");
        }
        return svc.doSwipe(direction, x1, y1, x2, y2, durationMs);
    }

    public static String performTypeText(String text, String ref, boolean pressEnter) {
        NexaAccessibilityService svc = sInstance;
        if (svc == null) {
            return errorJson("Full Android Control (Accessibility Service) is not enabled.");
        }
        return svc.doTypeText(text, ref, pressEnter);
    }

    public static String performGlobalActionByName(String action) {
        NexaAccessibilityService svc = sInstance;
        if (svc == null) {
            return errorJson("Full Android Control (Accessibility Service) is not enabled.");
        }
        return svc.doGlobalAction(action);
    }

    public static byte[] takeScreenshotJpeg(int maxSide, int quality) {
        NexaAccessibilityService svc = sInstance;
        if (svc == null) {
            return null;
        }
        return svc.doTakeScreenshot(maxSide, quality);
    }

    // ---- Implementation ----

    private String buildSnapshotJson() {
        AccessibilityNodeInfo root = getRootInActiveWindow();
        if (root == null) {
            return errorJson("No active Android window is readable right now.");
        }
        try {
            DisplayMetrics dm = getResources().getDisplayMetrics();
            JSONObject payload = new JSONObject();
            payload.put("ok", true);
            payload.put("package", root.getPackageName() == null ? "" : root.getPackageName().toString());
            payload.put("screenWidth", dm.widthPixels);
            payload.put("screenHeight", dm.heightPixels);

            JSONArray nodesArr = new JSONArray();
            LAST_REFS.clear();
            int[] counter = new int[]{0};
            walkTree(root, 0, counter, nodesArr);

            payload.put("count", nodesArr.length());
            payload.put("nodes", nodesArr);
            return payload.toString();
        } catch (Throwable t) {
            return errorJson("Failed to capture screen snapshot: " + t.getMessage());
        }
    }

    private void walkTree(AccessibilityNodeInfo node, int depth, int[] counter, JSONArray out) {
        if (node == null || depth > MAX_TREE_DEPTH || counter[0] >= MAX_SNAPSHOT_NODES) {
            return;
        }
        if (!node.isVisibleToUser()) {
            return;
        }

        boolean isPwd = node.isPassword();
        String rawText = (!isPwd && node.getText() != null) ? node.getText().toString().trim() : "";
        String desc = (!isPwd && node.getContentDescription() != null)
                ? node.getContentDescription().toString().trim() : "";
        boolean clickable = node.isClickable();
        boolean editable = node.isEditable();
        boolean scrollable = node.isScrollable();
        boolean checkable = node.isCheckable();
        boolean checked = isNodeChecked(node);
        boolean focused = node.isFocused();

        boolean meaningful = clickable || editable || scrollable || checkable || isPwd
                || !rawText.isEmpty() || !desc.isEmpty();

        if (meaningful) {
            Rect bounds = new Rect();
            node.getBoundsInScreen(bounds);
            if (bounds.width() > 0 && bounds.height() > 0) {
                counter[0]++;
                String ref = "a" + counter[0];
                String safeText = isPwd ? "[password redacted]" : truncate(rawText, 120);
                String safeDesc = isPwd ? "" : truncate(desc, 120);
                String role = simplifyClassName(node.getClassName());

                LAST_REFS.put(ref, new RefEntry(ref, bounds, safeText, safeDesc, clickable, editable, isPwd));
                try {
                    JSONObject item = new JSONObject();
                    item.put("ref", ref);
                    item.put("role", role);
                    if (!safeText.isEmpty()) item.put("text", safeText);
                    if (!safeDesc.isEmpty()) item.put("desc", safeDesc);
                    JSONArray b = new JSONArray();
                    b.put(bounds.left);
                    b.put(bounds.top);
                    b.put(bounds.width());
                    b.put(bounds.height());
                    item.put("bounds", b);
                    if (clickable) item.put("clickable", true);
                    if (editable) item.put("editable", true);
                    if (scrollable) item.put("scrollable", true);
                    if (checked) item.put("checked", true);
                    if (focused) item.put("focused", true);
                    if (isPwd) item.put("password", true);
                    out.put(item);
                } catch (Throwable ignored) {
                    // Skip malformed node.
                }
            }
        }

        int childCount = node.getChildCount();
        for (int i = 0; i < childCount && counter[0] < MAX_SNAPSHOT_NODES; i++) {
            AccessibilityNodeInfo child = node.getChild(i);
            if (child != null) {
                walkTree(child, depth + 1, counter, out);
            }
        }
    }

    private String doTap(int x, int y, String ref, String text, boolean longPress) {
        if (ref != null && !ref.trim().isEmpty()) {
            RefEntry entry = LAST_REFS.get(ref.trim());
            if (entry == null) {
                return errorJson("Unknown UI ref '" + ref + "'. Call android_screen_snapshot first.");
            }
            if (entry.bounds.width() <= 0 || entry.bounds.height() <= 0) {
                return errorJson("UI ref '" + ref + "' has empty bounds.");
            }
            int cx = entry.bounds.centerX();
            int cy = entry.bounds.centerY();
            boolean ok = dispatchTapGesture(cx, cy, longPress ? 650 : 60);
            return ok
                    ? okJson((longPress ? "Long-pressed " : "Tapped ") + ref + " at (" + cx + ", " + cy + ").")
                    : errorJson("Gesture failed on ref " + ref + ".");
        }

        if (text != null && !text.trim().isEmpty()) {
            AccessibilityNodeInfo root = getRootInActiveWindow();
            if (root == null) {
                return errorJson("No active window to search for '" + text + "'.");
            }
            AccessibilityNodeInfo match = findNodeByText(root, text.trim());
            if (match == null) {
                return errorJson("Could not find visible element matching '" + text + "'.");
            }
            if (!longPress) {
                AccessibilityNodeInfo clickable = findClickableAncestor(match);
                if (clickable != null && clickable.performAction(AccessibilityNodeInfo.ACTION_CLICK)) {
                    return okJson("Clicked '" + text.trim() + "'.");
                }
            }
            Rect bounds = new Rect();
            match.getBoundsInScreen(bounds);
            if (bounds.width() <= 0 || bounds.height() <= 0) {
                return errorJson("Element '" + text + "' has empty bounds.");
            }
            boolean ok = dispatchTapGesture(bounds.centerX(), bounds.centerY(), longPress ? 650 : 60);
            return ok
                    ? okJson((longPress ? "Long-pressed '" : "Tapped '") + text.trim() + "'.")
                    : errorJson("Gesture failed on '" + text.trim() + "'.");
        }

        if (x >= 0 && y >= 0) {
            boolean ok = dispatchTapGesture(x, y, longPress ? 650 : 60);
            return ok
                    ? okJson((longPress ? "Long-pressed" : "Tapped") + " (" + x + ", " + y + ").")
                    : errorJson("Gesture failed at (" + x + ", " + y + ").");
        }

        return errorJson("Tap requires ref, text, or coordinates.");
    }

    private String doSwipe(String direction, int x1, int y1, int x2, int y2, int durationMs) {
        DisplayMetrics dm = getResources().getDisplayMetrics();
        int w = Math.max(100, dm.widthPixels);
        int h = Math.max(100, dm.heightPixels);
        int dur = Math.max(50, Math.min(2000, durationMs <= 0 ? 300 : durationMs));

        int sx = x1;
        int sy = y1;
        int ex = x2;
        int ey = y2;
        if (direction != null && !direction.trim().isEmpty()) {
            String dir = direction.trim().toLowerCase(java.util.Locale.ROOT);
            switch (dir) {
                case "up":
                    // Scroll content down by swiping finger upward.
                    sx = w / 2;
                    sy = (int) (h * 0.72);
                    ex = w / 2;
                    ey = (int) (h * 0.25);
                    break;
                case "down":
                    sx = w / 2;
                    sy = (int) (h * 0.28);
                    ex = w / 2;
                    ey = (int) (h * 0.75);
                    break;
                case "left":
                    sx = (int) (w * 0.80);
                    sy = h / 2;
                    ex = (int) (w * 0.20);
                    ey = h / 2;
                    break;
                case "right":
                    sx = (int) (w * 0.20);
                    sy = h / 2;
                    ex = (int) (w * 0.80);
                    ey = h / 2;
                    break;
                default:
                    return errorJson("Unsupported swipe direction: " + direction);
            }
        }

        Path path = new Path();
        path.moveTo(sx, sy);
        path.lineTo(ex, ey);
        GestureDescription gesture = new GestureDescription.Builder()
                .addStroke(new GestureDescription.StrokeDescription(path, 0, dur))
                .build();
        boolean ok = dispatchGestureSync(gesture);
        return ok
                ? okJson("Swiped " + (direction != null && !direction.isEmpty()
                        ? direction : "(" + sx + "," + sy + ")->(" + ex + "," + ey + ")") + ".")
                : errorJson("Swipe gesture was cancelled or rejected.");
    }

    private String doTypeText(String text, String ref, boolean pressEnter) {
        if (text == null) {
            return errorJson("Text cannot be null.");
        }
        AccessibilityNodeInfo root = getRootInActiveWindow();
        if (root == null) {
            return errorJson("No active window available for text input.");
        }

        AccessibilityNodeInfo target = null;
        if (ref != null && !ref.trim().isEmpty()) {
            RefEntry entry = LAST_REFS.get(ref.trim());
            if (entry == null) {
                return errorJson("Unknown UI ref '" + ref + "'. Call android_screen_snapshot first.");
            }
            target = findNodeAtBounds(root, entry.bounds);
            if (target == null) {
                // Focus by tapping the field first (e.g. clickable search bar that expands an EditText).
                dispatchTapGesture(entry.bounds.centerX(), entry.bounds.centerY(), 60);
                sleepQuietly(180);
                root = getRootInActiveWindow();
            }
        }
        if (target == null && root != null) {
            target = root.findFocus(AccessibilityNodeInfo.FOCUS_INPUT);
        }
        if (target == null && root != null) {
            target = findFirstEditable(root);
        }
        if (target == null) {
            return errorJson("Could not find an editable text field on the current screen.");
        }

        target.performAction(AccessibilityNodeInfo.ACTION_FOCUS);
        target.performAction(AccessibilityNodeInfo.ACTION_CLICK);

        Bundle args = new Bundle();
        args.putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, text);
        boolean setOk = target.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, args);
        if (!setOk) {
            return errorJson("Active input field refused ACTION_SET_TEXT.");
        }

        if (pressEnter) {
            boolean enterOk = false;
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                enterOk = target.performAction(AccessibilityNodeInfo.AccessibilityAction.ACTION_IME_ENTER.getId());
            }
            if (!enterOk) {
                // Fallback: look for a visible Search / Send / Go button.
                AccessibilityNodeInfo refreshed = getRootInActiveWindow();
                if (refreshed != null) {
                    for (String label : new String[]{"Search", "Send", "Go", "Submit"}) {
                        AccessibilityNodeInfo btn = findNodeByText(refreshed, label);
                        if (btn != null) {
                            AccessibilityNodeInfo clickable = findClickableAncestor(btn);
                            if (clickable != null && clickable.performAction(AccessibilityNodeInfo.ACTION_CLICK)) {
                                break;
                            }
                        }
                    }
                }
            }
        }

        return okJson("Entered text" + (pressEnter ? " and submitted." : "."));
    }

    private String doGlobalAction(String action) {
        if (action == null) {
            return errorJson("Missing global action name.");
        }
        String a = action.trim().toLowerCase(java.util.Locale.ROOT);
        int code;
        switch (a) {
            case "home":
                code = GLOBAL_ACTION_HOME;
                break;
            case "back":
                code = GLOBAL_ACTION_BACK;
                break;
            case "recents":
                code = GLOBAL_ACTION_RECENTS;
                break;
            case "notifications":
                code = GLOBAL_ACTION_NOTIFICATIONS;
                break;
            case "quick_settings":
                code = GLOBAL_ACTION_QUICK_SETTINGS;
                break;
            case "lock_screen":
                code = GLOBAL_ACTION_LOCK_SCREEN;
                break;
            case "screenshot":
                code = GLOBAL_ACTION_TAKE_SCREENSHOT;
                break;
            case "power_dialog":
                code = GLOBAL_ACTION_POWER_DIALOG;
                break;
            default:
                return errorJson("Unknown global action: " + action);
        }
        boolean ok = performGlobalAction(code);
        return ok ? okJson("Performed " + a + ".") : errorJson("Android rejected global action " + a + ".");
    }

    private byte[] doTakeScreenshot(int maxSide, int quality) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) {
            return null;
        }
        int clampedMax = Math.max(240, Math.min(1440, maxSide <= 0 ? 720 : maxSide));
        int clampedQuality = Math.max(40, Math.min(95, quality <= 0 ? 72 : quality));
        CountDownLatch latch = new CountDownLatch(1);
        AtomicReference<byte[]> jpegRef = new AtomicReference<>(null);

        try {
            takeScreenshot(Display.DEFAULT_DISPLAY, SCREENSHOT_EXECUTOR, new TakeScreenshotCallback() {
                @Override
                public void onSuccess(ScreenshotResult screenshot) {
                    HardwareBuffer buffer = null;
                    Bitmap hwBitmap = null;
                    Bitmap softBitmap = null;
                    Bitmap scaledBitmap = null;
                    try {
                        buffer = screenshot.getHardwareBuffer();
                        ColorSpace cs = screenshot.getColorSpace();
                        hwBitmap = buffer != null ? Bitmap.wrapHardwareBuffer(buffer, cs) : null;
                        if (hwBitmap != null) {
                            softBitmap = hwBitmap.copy(Bitmap.Config.ARGB_8888, false);
                            Bitmap toEncode = softBitmap;
                            if (softBitmap != null) {
                                int w = softBitmap.getWidth();
                                int h = softBitmap.getHeight();
                                int largest = Math.max(w, h);
                                if (largest > clampedMax) {
                                    float ratio = (float) clampedMax / (float) largest;
                                    scaledBitmap = Bitmap.createScaledBitmap(
                                            softBitmap,
                                            Math.max(1, Math.round(w * ratio)),
                                            Math.max(1, Math.round(h * ratio)),
                                            true);
                                    toEncode = scaledBitmap;
                                }
                                ByteArrayOutputStream bos = new ByteArrayOutputStream();
                                if (toEncode.compress(Bitmap.CompressFormat.JPEG, clampedQuality, bos)) {
                                    jpegRef.set(bos.toByteArray());
                                }
                            }
                        }
                    } catch (Throwable t) {
                        Log.w(TAG, "Screenshot conversion failed: " + t.getMessage());
                    } finally {
                        if (scaledBitmap != null && scaledBitmap != softBitmap) scaledBitmap.recycle();
                        if (softBitmap != null) softBitmap.recycle();
                        if (hwBitmap != null) hwBitmap.recycle();
                        if (buffer != null) buffer.close();
                        latch.countDown();
                    }
                }

                @Override
                public void onFailure(int errorCode) {
                    Log.w(TAG, "takeScreenshot failed with code " + errorCode);
                    latch.countDown();
                }
            });
            latch.await(SCREENSHOT_TIMEOUT_MS, TimeUnit.MILLISECONDS);
        } catch (Throwable t) {
            Log.w(TAG, "takeScreenshot threw: " + t.getMessage());
        }
        return jpegRef.get();
    }

    private boolean dispatchTapGesture(int x, int y, long durationMs) {
        Path path = new Path();
        path.moveTo(x, y);
        GestureDescription gesture = new GestureDescription.Builder()
                .addStroke(new GestureDescription.StrokeDescription(path, 0, durationMs))
                .build();
        return dispatchGestureSync(gesture);
    }

    private boolean dispatchGestureSync(GestureDescription gesture) {
        // Never deadlock if invoked on Android's main Looper thread.
        if (Looper.myLooper() == Looper.getMainLooper()) {
            return dispatchGesture(gesture, null, null);
        }
        CountDownLatch latch = new CountDownLatch(1);
        AtomicBoolean completed = new AtomicBoolean(false);
        Handler mainHandler = new Handler(Looper.getMainLooper());
        mainHandler.post(() -> {
            boolean accepted = dispatchGesture(gesture, new GestureResultCallback() {
                @Override
                public void onCompleted(GestureDescription desc) {
                    completed.set(true);
                    latch.countDown();
                }

                @Override
                public void onCancelled(GestureDescription desc) {
                    completed.set(false);
                    latch.countDown();
                }
            }, null);
            if (!accepted) {
                completed.set(false);
                latch.countDown();
            }
        });
        try {
            latch.await(GESTURE_TIMEOUT_MS, TimeUnit.MILLISECONDS);
        } catch (InterruptedException ignored) {
            Thread.currentThread().interrupt();
        }
        return completed.get();
    }

    private static AccessibilityNodeInfo findNodeByText(AccessibilityNodeInfo root, String query) {
        String needle = query.toLowerCase(java.util.Locale.ROOT);
        Deque<AccessibilityNodeInfo> queue = new ArrayDeque<>();
        queue.add(root);
        AccessibilityNodeInfo partial = null;
        int visited = 0;
        while (!queue.isEmpty() && visited < 400) {
            AccessibilityNodeInfo cur = queue.pollFirst();
            if (cur == null) continue;
            visited++;
            if (!cur.isPassword() && cur.isVisibleToUser()) {
                String t = cur.getText() == null ? "" : cur.getText().toString().trim();
                String d = cur.getContentDescription() == null ? "" : cur.getContentDescription().toString().trim();
                String tl = t.toLowerCase(java.util.Locale.ROOT);
                String dl = d.toLowerCase(java.util.Locale.ROOT);
                if (tl.equals(needle) || dl.equals(needle)) {
                    return cur;
                }
                if (partial == null && (tl.contains(needle) || dl.contains(needle))) {
                    partial = cur;
                }
            }
            int cc = cur.getChildCount();
            for (int i = 0; i < cc; i++) {
                AccessibilityNodeInfo ch = cur.getChild(i);
                if (ch != null) queue.addLast(ch);
            }
        }
        return partial;
    }

    private static AccessibilityNodeInfo findClickableAncestor(AccessibilityNodeInfo node) {
        AccessibilityNodeInfo cur = node;
        int hops = 0;
        while (cur != null && hops < 6) {
            if (cur.isClickable()) return cur;
            cur = cur.getParent();
            hops++;
        }
        return null;
    }

    private static AccessibilityNodeInfo findNodeAtBounds(AccessibilityNodeInfo root, Rect targetBounds) {
        Deque<AccessibilityNodeInfo> queue = new ArrayDeque<>();
        queue.add(root);
        int visited = 0;
        while (!queue.isEmpty() && visited < 400) {
            AccessibilityNodeInfo cur = queue.pollFirst();
            if (cur == null) continue;
            visited++;
            Rect b = new Rect();
            cur.getBoundsInScreen(b);
            if (b.equals(targetBounds) && cur.isEditable()) {
                return cur;
            }
            int cc = cur.getChildCount();
            for (int i = 0; i < cc; i++) {
                AccessibilityNodeInfo ch = cur.getChild(i);
                if (ch != null) queue.addLast(ch);
            }
        }
        return null;
    }

    private static AccessibilityNodeInfo findFirstEditable(AccessibilityNodeInfo root) {
        Deque<AccessibilityNodeInfo> queue = new ArrayDeque<>();
        queue.add(root);
        int visited = 0;
        while (!queue.isEmpty() && visited < 400) {
            AccessibilityNodeInfo cur = queue.pollFirst();
            if (cur == null) continue;
            visited++;
            if (cur.isEditable() && cur.isVisibleToUser()) {
                return cur;
            }
            int cc = cur.getChildCount();
            for (int i = 0; i < cc; i++) {
                AccessibilityNodeInfo ch = cur.getChild(i);
                if (ch != null) queue.addLast(ch);
            }
        }
        return null;
    }

    @SuppressWarnings("deprecation")
    private static boolean isNodeChecked(AccessibilityNodeInfo node) {
        return node.isChecked();
    }

    private static String simplifyClassName(CharSequence cls) {
        if (cls == null) return "view";
        String s = cls.toString();
        int dot = s.lastIndexOf('.');
        return dot >= 0 ? s.substring(dot + 1) : s;
    }

    private static String truncate(String s, int max) {
        if (s == null || s.length() <= max) return s == null ? "" : s;
        return s.substring(0, max) + "...";
    }

    private static void sleepQuietly(long ms) {
        try {
            Thread.sleep(ms);
        } catch (InterruptedException ignored) {
            Thread.currentThread().interrupt();
        }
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
            return "{\"ok\":false,\"error\":\"Accessibility error\"}";
        }
    }
}
