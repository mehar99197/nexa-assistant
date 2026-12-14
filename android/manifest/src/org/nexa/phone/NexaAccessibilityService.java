package org.nexa.phone;

import android.accessibilityservice.AccessibilityService;
import android.accessibilityservice.GestureDescription;
import android.graphics.Path;
import android.graphics.Rect;
import android.os.Build;
import android.os.Bundle;
import android.util.DisplayMetrics;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityNodeInfo;

import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;

public class NexaAccessibilityService extends AccessibilityService {
    private static volatile NexaAccessibilityService sInstance;

    private static final class NodeSnap {
        final String ref;
        final String label;
        final String viewId;
        final String role;
        final Rect bounds;
        final boolean clickable;
        final boolean editable;

        NodeSnap(String ref, String label, String viewId, String role, Rect bounds, boolean clickable, boolean editable) {
            this.ref = ref;
            this.label = label;
            this.viewId = viewId;
            this.role = role;
            this.bounds = bounds;
            this.clickable = clickable;
            this.editable = editable;
        }
    }

    private static final Map<String, NodeSnap> sLastRefs = new ConcurrentHashMap<>();

    @Override
    protected void onServiceConnected() {
        super.onServiceConnected();
        sInstance = this;
    }

    @Override
    public void onAccessibilityEvent(AccessibilityEvent event) {
        // On-demand queries inspect getRootInActiveWindow() directly.
    }

    @Override
    public void onInterrupt() {
        // Nothing stateful to tear down.
    }

    @Override
    public boolean onUnbind(android.content.Intent intent) {
        sInstance = null;
        sLastRefs.clear();
        return super.onUnbind(intent);
    }

    @Override
    public void onDestroy() {
        sInstance = null;
        sLastRefs.clear();
        super.onDestroy();
    }

    public static boolean isConnected() {
        return sInstance != null;
    }

    private static String shortRole(CharSequence className) {
        if (className == null) return "View";
        String s = className.toString();
        int dot = s.lastIndexOf('.');
        return dot >= 0 && dot + 1 < s.length() ? s.substring(dot + 1) : s;
    }

    private static String nodeLabel(AccessibilityNodeInfo node) {
        CharSequence t = node.getText();
        if (t != null && t.length() > 0) return t.toString().trim();
        CharSequence d = node.getContentDescription();
        if (d != null && d.length() > 0) return d.toString().trim();
        if (Build.VERSION.SDK_INT >= 26) {
            CharSequence h = node.getHintText();
            if (h != null && h.length() > 0) return h.toString().trim();
        }
        return "";
    }

    private static void collectNodes(AccessibilityNodeInfo node, List<NodeSnap> out, int depth) {
        if (node == null || out.size() >= 120 || depth > 24) return;
        if (node.isVisibleToUser()) {
            String label = nodeLabel(node);
            boolean clickable = node.isClickable();
            boolean editable = node.isEditable();
            if (!label.isEmpty() || clickable || editable) {
                Rect r = new Rect();
                node.getBoundsInScreen(r);
                if (r.width() > 0 && r.height() > 0) {
                    String ref = "p" + (out.size() + 1);
                    String vid = node.getViewIdResourceName();
                    out.add(new NodeSnap(ref, label, vid != null ? vid : "", shortRole(node.getClassName()),
                            r, clickable, editable));
                }
            }
        }
        int count = node.getChildCount();
        for (int i = 0; i < count && out.size() < 120; i++) {
            AccessibilityNodeInfo child = node.getChild(i);
            if (child != null) {
                collectNodes(child, out, depth + 1);
            }
        }
    }

    public static String snapshotScreen() {
        NexaAccessibilityService svc = sInstance;
        if (svc == null) {
            return "ERR: Nexa Screen Control (Accessibility) is not enabled. Open Settings -> Accessibility -> Nexa Screen & Voice Control.";
        }
        try {
            AccessibilityNodeInfo root = svc.getRootInActiveWindow();
            if (root == null) return "ERR: No active window available right now.";
            String pkg = root.getPackageName() != null ? root.getPackageName().toString() : "unknown";
            List<NodeSnap> snaps = new ArrayList<>();
            collectNodes(root, snaps, 0);
            sLastRefs.clear();
            StringBuilder sb = new StringBuilder();
            sb.append("Active app: ").append(pkg).append('\n');
            for (NodeSnap s : snaps) {
                sLastRefs.put(s.ref, s);
                sb.append('[').append(s.ref).append("] ").append(s.role);
                if (!s.label.isEmpty()) {
                    String clean = s.label.replace('\n', ' ');
                    if (clean.length() > 80) clean = clean.substring(0, 80) + "...";
                    sb.append(" \"").append(clean).append('"');
                }
                if (s.editable) sb.append(" editable");
                if (s.clickable) sb.append(" clickable");
                sb.append(" bounds=[").append(s.bounds.left).append(',').append(s.bounds.top)
                        .append("][").append(s.bounds.right).append(',').append(s.bounds.bottom).append("]\n");
            }
            if (snaps.isEmpty()) sb.append("(No visible interactive elements found.)\n");
            return sb.toString().trim();
        } catch (Throwable t) {
            return "ERR: snapshot failed: " + t.getMessage();
        }
    }

    private static boolean dispatchTapGesture(NexaAccessibilityService svc, float x, float y) {
        Path path = new Path();
        path.moveTo(x, y);
        GestureDescription.StrokeDescription stroke = new GestureDescription.StrokeDescription(path, 0, 60);
        GestureDescription gesture = new GestureDescription.Builder().addStroke(stroke).build();
        CountDownLatch latch = new CountDownLatch(1);
        AtomicBoolean ok = new AtomicBoolean(false);
        boolean dispatched = svc.dispatchGesture(gesture, new GestureResultCallback() {
            @Override
            public void onCompleted(GestureDescription gestureDescription) {
                ok.set(true);
                latch.countDown();
            }

            @Override
            public void onCancelled(GestureDescription gestureDescription) {
                ok.set(false);
                latch.countDown();
            }
        }, null);
        if (!dispatched) return false;
        try {
            latch.await(1200, TimeUnit.MILLISECONDS);
        } catch (InterruptedException ignored) {
            Thread.currentThread().interrupt();
        }
        return ok.get();
    }

    private static AccessibilityNodeInfo findMatchingNode(AccessibilityNodeInfo root, String query,
                                                          boolean requireEditable, boolean exactOnly) {
        if (root == null) return null;
        String q = query.trim().toLowerCase(Locale.ROOT);
        if (root.isVisibleToUser()) {
            if (!requireEditable || root.isEditable()) {
                String lbl = nodeLabel(root).toLowerCase(Locale.ROOT);
                String vid = root.getViewIdResourceName() != null
                        ? root.getViewIdResourceName().toLowerCase(Locale.ROOT) : "";
                boolean hit = exactOnly
                        ? (!lbl.isEmpty() && lbl.equals(q))
                        : ((!lbl.isEmpty() && lbl.contains(q)) || (!vid.isEmpty() && vid.endsWith("/" + q)));
                if (hit) return root;
            }
        }
        int count = root.getChildCount();
        for (int i = 0; i < count; i++) {
            AccessibilityNodeInfo child = root.getChild(i);
            if (child != null) {
                AccessibilityNodeInfo found = findMatchingNode(child, query, requireEditable, exactOnly);
                if (found != null) return found;
            }
        }
        return null;
    }

    private static AccessibilityNodeInfo findFirstEditable(AccessibilityNodeInfo root) {
        if (root == null) return null;
        if (root.isVisibleToUser() && root.isEditable()) return root;
        int count = root.getChildCount();
        for (int i = 0; i < count; i++) {
            AccessibilityNodeInfo child = root.getChild(i);
            if (child != null) {
                AccessibilityNodeInfo found = findFirstEditable(child);
                if (found != null) return found;
            }
        }
        return null;
    }

    private static boolean clickNodeOrParent(AccessibilityNodeInfo node) {
        AccessibilityNodeInfo cur = node;
        int hops = 0;
        while (cur != null && hops < 6) {
            if (cur.isClickable() && cur.performAction(AccessibilityNodeInfo.ACTION_CLICK)) {
                return true;
            }
            cur = cur.getParent();
            hops++;
        }
        return false;
    }

    public static String tapTarget(String target, int x, int y) {
        NexaAccessibilityService svc = sInstance;
        if (svc == null) {
            return "ERR: Nexa Screen Control (Accessibility) is not enabled.";
        }
        try {
            if (x >= 0 && y >= 0) {
                boolean ok = dispatchTapGesture(svc, x, y);
                return ok ? ("OK: Tapped (" + x + ", " + y + ").") : "ERR: Gesture tap was cancelled.";
            }
            String q = target != null ? target.trim() : "";
            if (q.isEmpty()) return "ERR: Provide a ref, label, or (x, y) coordinates to tap.";

            NodeSnap snap = sLastRefs.get(q.toLowerCase(Locale.ROOT));
            if (snap != null) {
                AccessibilityNodeInfo root = svc.getRootInActiveWindow();
                if (root != null && !snap.label.isEmpty()) {
                    AccessibilityNodeInfo live = findMatchingNode(root, snap.label, false, true);
                    if (live != null && clickNodeOrParent(live)) {
                        return "OK: Tapped [" + snap.ref + "] \"" + snap.label + "\".";
                    }
                }
                boolean ok = dispatchTapGesture(svc, snap.bounds.centerX(), snap.bounds.centerY());
                return ok ? ("OK: Tapped [" + snap.ref + "] at (" + snap.bounds.centerX() + ", " + snap.bounds.centerY() + ").")
                        : "ERR: Could not tap [" + snap.ref + "].";
            }

            AccessibilityNodeInfo root = svc.getRootInActiveWindow();
            if (root == null) return "ERR: No active window available.";
            AccessibilityNodeInfo found = findMatchingNode(root, q, false, true);
            if (found == null) found = findMatchingNode(root, q, false, false);
            if (found == null) return "ERR: Could not find \"" + q + "\" on screen.";
            if (clickNodeOrParent(found)) return "OK: Tapped \"" + q + "\".";
            Rect r = new Rect();
            found.getBoundsInScreen(r);
            if (r.width() > 0 && r.height() > 0 && dispatchTapGesture(svc, r.centerX(), r.centerY())) {
                return "OK: Tapped \"" + q + "\" at (" + r.centerX() + ", " + r.centerY() + ").";
            }
            return "ERR: Element \"" + q + "\" could not be tapped.";
        } catch (Throwable t) {
            return "ERR: tap failed: " + t.getMessage();
        }
    }

    public static String typeText(String target, String text, boolean submit) {
        NexaAccessibilityService svc = sInstance;
        if (svc == null) {
            return "ERR: Nexa Screen Control (Accessibility) is not enabled.";
        }
        try {
            AccessibilityNodeInfo root = svc.getRootInActiveWindow();
            if (root == null) return "ERR: No active window available.";
            String q = target != null ? target.trim() : "";
            AccessibilityNodeInfo field = null;
            if (!q.isEmpty()) {
                NodeSnap snap = sLastRefs.get(q.toLowerCase(Locale.ROOT));
                if (snap != null && !snap.label.isEmpty()) {
                    field = findMatchingNode(root, snap.label, true, false);
                }
                if (field == null) field = findMatchingNode(root, q, true, true);
                if (field == null) field = findMatchingNode(root, q, true, false);
                if (field == null) {
                    AccessibilityNodeInfo any = findMatchingNode(root, q, false, false);
                    if (any != null) {
                        clickNodeOrParent(any);
                        field = root.findFocus(AccessibilityNodeInfo.FOCUS_INPUT);
                    }
                }
            }
            if (field == null) field = root.findFocus(AccessibilityNodeInfo.FOCUS_INPUT);
            if (field == null || !field.isEditable()) field = findFirstEditable(root);
            if (field == null) return "ERR: No editable text field found on screen.";

            field.performAction(AccessibilityNodeInfo.ACTION_FOCUS);
            field.performAction(AccessibilityNodeInfo.ACTION_CLICK);
            Bundle args = new Bundle();
            args.putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, text != null ? text : "");
            boolean ok = field.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, args);
            if (!ok) return "ERR: Could not set text in the target field.";

            if (submit) {
                boolean submitted = false;
                if (Build.VERSION.SDK_INT >= 30) {
                    submitted = field.performAction(AccessibilityNodeInfo.AccessibilityAction.ACTION_IME_ENTER.getId());
                }
                if (!submitted) {
                    AccessibilityNodeInfo sendBtn = findMatchingNode(root, "send", false, true);
                    if (sendBtn == null) sendBtn = findMatchingNode(root, "search", false, true);
                    if (sendBtn != null) clickNodeOrParent(sendBtn);
                }
            }
            return "OK: Typed text" + (submit ? " and submitted." : ".");
        } catch (Throwable t) {
            return "ERR: type failed: " + t.getMessage();
        }
    }

    public static String scrollScreen(String direction) {
        NexaAccessibilityService svc = sInstance;
        if (svc == null) {
            return "ERR: Nexa Screen Control (Accessibility) is not enabled.";
        }
        try {
            String dir = direction != null ? direction.trim().toLowerCase(Locale.ROOT) : "down";
            DisplayMetrics dm = svc.getResources().getDisplayMetrics();
            float cx = dm.widthPixels * 0.5f;
            float cy = dm.heightPixels * 0.5f;
            float x1 = cx, y1 = cy, x2 = cx, y2 = cy;
            if ("down".equals(dir)) {
                y1 = dm.heightPixels * 0.72f;
                y2 = dm.heightPixels * 0.28f;
            } else if ("up".equals(dir)) {
                y1 = dm.heightPixels * 0.28f;
                y2 = dm.heightPixels * 0.72f;
            } else if ("left".equals(dir)) {
                x1 = dm.widthPixels * 0.78f;
                x2 = dm.widthPixels * 0.22f;
            } else if ("right".equals(dir)) {
                x1 = dm.widthPixels * 0.22f;
                x2 = dm.widthPixels * 0.78f;
            } else {
                return "ERR: Direction must be up, down, left, or right.";
            }
            Path path = new Path();
            path.moveTo(x1, y1);
            path.lineTo(x2, y2);
            GestureDescription.StrokeDescription stroke = new GestureDescription.StrokeDescription(path, 0, 280);
            GestureDescription gesture = new GestureDescription.Builder().addStroke(stroke).build();
            CountDownLatch latch = new CountDownLatch(1);
            AtomicBoolean ok = new AtomicBoolean(false);
            if (!svc.dispatchGesture(gesture, new GestureResultCallback() {
                @Override
                public void onCompleted(GestureDescription gd) {
                    ok.set(true);
                    latch.countDown();
                }

                @Override
                public void onCancelled(GestureDescription gd) {
                    ok.set(false);
                    latch.countDown();
                }
            }, null)) {
                return "ERR: Could not dispatch scroll gesture.";
            }
            latch.await(1500, TimeUnit.MILLISECONDS);
            return ok.get() ? ("OK: Scrolled " + dir + ".") : "ERR: Scroll gesture was cancelled.";
        } catch (Throwable t) {
            return "ERR: scroll failed: " + t.getMessage();
        }
    }

    public static String performGlobal(String action) {
        NexaAccessibilityService svc = sInstance;
        if (svc == null) {
            return "ERR: Nexa Screen Control (Accessibility) is not enabled.";
        }
        String a = action != null ? action.trim().toLowerCase(Locale.ROOT) : "";
        int code;
        switch (a) {
            case "back":
                code = GLOBAL_ACTION_BACK;
                break;
            case "home":
                code = GLOBAL_ACTION_HOME;
                break;
            case "recents":
            case "recent":
                code = GLOBAL_ACTION_RECENTS;
                break;
            case "notifications":
                code = GLOBAL_ACTION_NOTIFICATIONS;
                break;
            case "quick_settings":
            case "quicksettings":
                code = GLOBAL_ACTION_QUICK_SETTINGS;
                break;
            case "lock":
            case "lock_screen":
                if (Build.VERSION.SDK_INT >= 28) {
                    code = GLOBAL_ACTION_LOCK_SCREEN;
                } else {
                    return "ERR: Lock screen requires Android 9 or newer.";
                }
                break;
            case "screenshot":
                if (Build.VERSION.SDK_INT >= 28) {
                    code = GLOBAL_ACTION_TAKE_SCREENSHOT;
                } else {
                    return "ERR: Screenshot requires Android 9 or newer.";
                }
                break;
            default:
                return "ERR: Unknown global action \"" + a + "\".";
        }
        boolean ok = svc.performGlobalAction(code);
        return ok ? ("OK: Performed " + a + ".") : ("ERR: Global action \"" + a + "\" was refused.");
    }
}
