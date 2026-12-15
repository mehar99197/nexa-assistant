package org.nexa.phone;

import android.Manifest;
import android.app.assist.AssistStructure;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.graphics.Bitmap;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.service.voice.VoiceInteractionSession;
import android.speech.RecognitionListener;
import android.speech.RecognizerIntent;
import android.speech.SpeechRecognizer;
import android.text.TextUtils;
import android.util.Base64;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.inputmethod.EditorInfo;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Gemini-style floating bottom-sheet overlay for Nexa Assistant.
 * Triggered system-wide via corner-swipe, long-press Home, or long-press Power over ANY app,
 * without closing the foreground app so Nexa can inspect its screen, see through the camera,
 * execute multi-step Android Accessibility & system tools, or relay to the paired PC live.
 */
public class NexaVoiceInteractionSession extends VoiceInteractionSession {
    private static final int MAX_AI_ROUNDS = 6;
    private static final int MAX_CONTINUATIONS = 2;
    private static final Set<String> KNOWN_TOOLS = new HashSet<>(Arrays.asList(
            "phone_open_app", "phone_list_apps", "phone_call", "phone_send_message",
            "phone_flashlight", "phone_volume", "phone_media", "phone_settings",
            "phone_open_url", "phone_alarm_timer", "phone_status", "phone_camera_snapshot",
            "phone_ui_snapshot", "phone_ui_tap", "phone_ui_type", "phone_ui_scroll",
            "phone_global_action", "pc_control"
    ));

    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private final ExecutorService executor = Executors.newSingleThreadExecutor();
    private final AtomicInteger sessionGen = new AtomicInteger(0);

    private SpeechRecognizer recognizer;
    private boolean sheetVisible = false;
    private boolean listening = false;
    private boolean liveMode = false;
    private boolean attachScreenNext = false;
    private boolean pcScreenToggle = false;
    private boolean pcHardcoreToggle = false;

    private volatile String screenContext = "";
    private volatile String screenJpegBase64 = "";
    private JSONArray conversation = new JSONArray();

    private TextView proBadge;
    private TextView statusPill;
    private TextView outputView;
    private ScrollView outputScroll;
    private EditText inputField;
    private TextView micBtn;
    private TextView screenChip;
    private TextView cameraChip;
    private TextView liveChip;
    private TextView pcScreenChip;
    private TextView pcHardcoreChip;

    public NexaVoiceInteractionSession(Context context) {
        super(context);
    }

    private int dp(int v) {
        return Math.round(TypedValue.applyDimension(
                TypedValue.COMPLEX_UNIT_DIP, v, getContext().getResources().getDisplayMetrics()));
    }

    @Override
    public View onCreateContentView() {
        Context ctx = getContext();

        FrameLayout backdrop = new FrameLayout(ctx);
        backdrop.setLayoutParams(new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        backdrop.setBackgroundColor(Color.parseColor("#66000000"));
        backdrop.setOnClickListener(v -> hide());

        LinearLayout sheet = new LinearLayout(ctx);
        sheet.setOrientation(LinearLayout.VERTICAL);
        sheet.setClickable(true);
        GradientDrawable cardBg = new GradientDrawable();
        cardBg.setColor(Color.parseColor("#F5111624"));
        cardBg.setCornerRadii(new float[]{dp(24), dp(24), dp(24), dp(24), 0, 0, 0, 0});
        cardBg.setStroke(dp(1), Color.parseColor("#5538BDF8"));
        sheet.setBackground(cardBg);
        sheet.setPadding(dp(16), dp(12), dp(16), dp(16));

        FrameLayout.LayoutParams sheetLp = new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM);
        backdrop.addView(sheet, sheetLp);

        // Drag handle pill
        View handle = new View(ctx);
        GradientDrawable handleBg = new GradientDrawable();
        handleBg.setColor(Color.parseColor("#44FFFFFF"));
        handleBg.setCornerRadius(dp(3));
        handle.setBackground(handleBg);
        LinearLayout.LayoutParams handleLp = new LinearLayout.LayoutParams(dp(40), dp(4));
        handleLp.gravity = Gravity.CENTER_HORIZONTAL;
        handleLp.bottomMargin = dp(10);
        sheet.addView(handle, handleLp);

        // Header row: Brand + Pro Badge + Status + Open App + Close
        LinearLayout header = new LinearLayout(ctx);
        header.setOrientation(LinearLayout.HORIZONTAL);
        header.setGravity(Gravity.CENTER_VERTICAL);

        TextView title = new TextView(ctx);
        title.setText("\u2726 Nexa");
        title.setTextColor(Color.parseColor("#38BDF8"));
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 17);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        header.addView(title);

        proBadge = makeChipButton(ctx, "PRO", "#2938BDF8", "#38BDF8");
        proBadge.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10);
        proBadge.setPadding(dp(7), dp(2), dp(7), dp(2));
        proBadge.setVisibility(View.GONE);
        LinearLayout.LayoutParams proLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        proLp.leftMargin = dp(6);
        header.addView(proBadge, proLp);

        statusPill = new TextView(ctx);
        statusPill.setText("Listening\u2026");
        statusPill.setTextColor(Color.parseColor("#E2E8F0"));
        statusPill.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        statusPill.setSingleLine(true);
        statusPill.setEllipsize(TextUtils.TruncateAt.END);
        GradientDrawable pillBg = new GradientDrawable();
        pillBg.setColor(Color.parseColor("#2438BDF8"));
        pillBg.setCornerRadius(dp(12));
        statusPill.setBackground(pillBg);
        statusPill.setPadding(dp(9), dp(4), dp(9), dp(4));
        LinearLayout.LayoutParams pillLp = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        pillLp.leftMargin = dp(8);
        pillLp.rightMargin = dp(8);
        header.addView(statusPill, pillLp);

        TextView openAppBtn = makeChipButton(ctx, "App", "#1E293B", "#E2E8F0");
        openAppBtn.setOnClickListener(v -> launchFullApp(""));
        header.addView(openAppBtn);

        TextView closeBtn = makeChipButton(ctx, "\u2715", "#1E293B", "#94A3B8");
        LinearLayout.LayoutParams closeLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        closeLp.leftMargin = dp(6);
        closeBtn.setOnClickListener(v -> hide());
        header.addView(closeBtn, closeLp);

        sheet.addView(header);

        // Scrollable transcript / response display
        outputScroll = new ScrollView(ctx);
        LinearLayout.LayoutParams scrollLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        scrollLp.topMargin = dp(10);
        scrollLp.bottomMargin = dp(10);
        outputScroll.setVerticalScrollBarEnabled(false);

        outputView = new TextView(ctx);
        outputView.setText("Speak or type — Nexa can control apps, read this screen, look through your camera, or run PC tasks.");
        outputView.setTextColor(Color.parseColor("#F1F5F9"));
        outputView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14.5f);
        outputView.setLineSpacing(dp(3), 1.0f);
        outputView.setMaxLines(9);
        outputScroll.addView(outputView);
        sheet.addView(outputScroll, scrollLp);

        // Gemini-style quick action chips bar (Screen, Camera, Live, PC Screen, PC Hardcore)
        HorizontalScrollView chipScroll = new HorizontalScrollView(ctx);
        chipScroll.setHorizontalScrollBarEnabled(false);
        LinearLayout.LayoutParams chipScrollLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        chipScrollLp.bottomMargin = dp(10);

        LinearLayout chipRow = new LinearLayout(ctx);
        chipRow.setOrientation(LinearLayout.HORIZONTAL);
        chipRow.setGravity(Gravity.CENTER_VERTICAL);

        screenChip = makeChipButton(ctx, "Screen", "#1E293B", "#E2E8F0");
        screenChip.setOnClickListener(v -> onScreenChipClicked());
        chipRow.addView(screenChip, chipMargin(0));

        cameraChip = makeChipButton(ctx, "Camera", "#1E293B", "#E2E8F0");
        cameraChip.setOnClickListener(v -> onCameraChipClicked());
        chipRow.addView(cameraChip, chipMargin(6));

        liveChip = makeChipButton(ctx, "Live: Off", "#1E293B", "#E2E8F0");
        liveChip.setOnClickListener(v -> toggleLiveMode());
        chipRow.addView(liveChip, chipMargin(6));

        pcScreenChip = makeChipButton(ctx, "PC Screen", "#1E293B", "#94A3B8");
        pcScreenChip.setVisibility(View.GONE);
        pcScreenChip.setOnClickListener(v -> {
            pcScreenToggle = !pcScreenToggle;
            NexaAndroidBridge.requestPcControlFromOverlay("screen", pcScreenToggle);
            styleChip(pcScreenChip, pcScreenToggle ? "#0284C7" : "#1E293B", pcScreenToggle ? "#FFFFFF" : "#E2E8F0");
            setUiStatus(pcScreenToggle ? "PC Screen ON" : "PC Screen OFF");
        });
        chipRow.addView(pcScreenChip, chipMargin(6));

        pcHardcoreChip = makeChipButton(ctx, "Hardcore", "#1E293B", "#94A3B8");
        pcHardcoreChip.setVisibility(View.GONE);
        pcHardcoreChip.setOnClickListener(v -> {
            pcHardcoreToggle = !pcHardcoreToggle;
            NexaAndroidBridge.requestPcControlFromOverlay("hardcore", pcHardcoreToggle);
            styleChip(pcHardcoreChip, pcHardcoreToggle ? "#DC2626" : "#1E293B", pcHardcoreToggle ? "#FFFFFF" : "#E2E8F0");
            setUiStatus(pcHardcoreToggle ? "PC Hardcore ON" : "PC Hardcore OFF");
        });
        chipRow.addView(pcHardcoreChip, chipMargin(6));

        chipScroll.addView(chipRow);
        sheet.addView(chipScroll, chipScrollLp);

        // Input row: EditText + Send + Mic
        LinearLayout inputRow = new LinearLayout(ctx);
        inputRow.setOrientation(LinearLayout.HORIZONTAL);
        inputRow.setGravity(Gravity.CENTER_VERTICAL);

        inputField = new EditText(ctx);
        inputField.setHint("Ask Nexa or control phone\u2026");
        inputField.setHintTextColor(Color.parseColor("#64748B"));
        inputField.setTextColor(Color.WHITE);
        inputField.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        inputField.setSingleLine(true);
        inputField.setImeOptions(EditorInfo.IME_ACTION_SEND);
        GradientDrawable inputBg = new GradientDrawable();
        inputBg.setColor(Color.parseColor("#1A2236"));
        inputBg.setCornerRadius(dp(18));
        inputBg.setStroke(dp(1), Color.parseColor("#334155"));
        inputField.setBackground(inputBg);
        inputField.setPadding(dp(14), dp(10), dp(14), dp(10));
        inputField.setOnEditorActionListener((tv, actionId, ev) -> {
            if (actionId == EditorInfo.IME_ACTION_SEND || actionId == EditorInfo.IME_ACTION_DONE) {
                submitTyped();
                return true;
            }
            return false;
        });
        inputRow.addView(inputField, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        TextView sendBtn = makeChipButton(ctx, "Send", "#0284C7", "#FFFFFF");
        sendBtn.setOnClickListener(v -> submitTyped());
        inputRow.addView(sendBtn, chipMargin(8));

        micBtn = makeChipButton(ctx, "Mic", "#0EA5E9", "#FFFFFF");
        micBtn.setOnClickListener(v -> {
            if (listening) {
                stopListening();
            } else {
                startListening();
            }
        });
        inputRow.addView(micBtn, chipMargin(6));

        sheet.addView(inputRow);
        return backdrop;
    }

    private LinearLayout.LayoutParams chipMargin(int leftDp) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.leftMargin = dp(leftDp);
        return lp;
    }

    private TextView makeChipButton(Context ctx, String label, String bgHex, String fgHex) {
        TextView tv = new TextView(ctx);
        tv.setText(label);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f);
        tv.setTypeface(Typeface.DEFAULT_BOLD);
        tv.setGravity(Gravity.CENTER);
        tv.setPadding(dp(11), dp(7), dp(11), dp(7));
        styleChip(tv, bgHex, fgHex);
        return tv;
    }

    private void styleChip(TextView tv, String bgHex, String fgHex) {
        if (tv == null) return;
        tv.setTextColor(Color.parseColor(fgHex));
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(Color.parseColor(bgHex));
        bg.setCornerRadius(dp(16));
        tv.setBackground(bg);
    }

    private void refreshDynamicHeaderAndChips() {
        mainHandler.post(() -> {
            if (proBadge != null) {
                boolean pro = NexaAndroidBridge.isProEntitled();
                proBadge.setVisibility(pro ? View.VISIBLE : View.GONE);
                if (pro) {
                    String plan = NexaAndroidBridge.proPlan();
                    proBadge.setText((plan != null && !plan.isEmpty()) ? plan.toUpperCase(Locale.ROOT) : "PRO");
                }
            }
            boolean pcOnline = NexaAndroidBridge.isPcOnline();
            if (pcScreenChip != null) pcScreenChip.setVisibility(pcOnline ? View.VISIBLE : View.GONE);
            if (pcHardcoreChip != null) pcHardcoreChip.setVisibility(pcOnline ? View.VISIBLE : View.GONE);
            if (screenChip != null) {
                styleChip(screenChip, attachScreenNext ? "#0284C7" : "#1E293B", attachScreenNext ? "#FFFFFF" : "#E2E8F0");
            }
            if (liveChip != null) {
                liveChip.setText(liveMode ? "Live: On" : "Live: Off");
                styleChip(liveChip, liveMode ? "#0EA5E9" : "#1E293B", liveMode ? "#FFFFFF" : "#E2E8F0");
            }
        });
    }

    private void toggleLiveMode() {
        liveMode = !liveMode;
        refreshDynamicHeaderAndChips();
        if (liveMode) {
            setUiStatus("Live mode ON");
            if (!listening) startListening();
        } else {
            setUiStatus("Live mode OFF");
        }
    }

    private void onScreenChipClicked() {
        String typed = inputField != null && inputField.getText() != null ? inputField.getText().toString().trim() : "";
        if (!typed.isEmpty()) {
            attachScreenNext = true;
            refreshDynamicHeaderAndChips();
            submitTyped();
            return;
        }
        stopListening();
        attachScreenNext = true;
        refreshDynamicHeaderAndChips();
        handleCommand("What is currently on my screen? Summarize clearly.");
    }

    private void onCameraChipClicked() {
        stopListening();
        final Context ctx = getContext();
        final int gen = sessionGen.incrementAndGet();
        final String typed = inputField != null && inputField.getText() != null ? inputField.getText().toString().trim() : "";
        if (inputField != null) inputField.setText("");
        final String prompt = typed.isEmpty() ? "Describe objectively what you see in front of the camera." : typed;

        setUiStatus("Capturing camera\u2026");
        setUiOutput("Capturing rear camera photo\u2026");

        executor.execute(() -> {
            String cap = NexaAndroidBridge.captureCameraJpegBase64(ctx, "back");
            if (gen != sessionGen.get()) return;
            if (cap == null || !cap.startsWith("OK_B64:")) {
                String err = cap != null && cap.startsWith("ERR:") ? cap.substring(4).trim() : "Could not capture camera photo.";
                setUiStatus("Camera error");
                setUiOutput(err);
                return;
            }
            String b64 = cap.substring(7);
            dispatchPromptWithOptionalImage(ctx, gen, prompt, b64, false);
        });
    }

    @Override
    public void onShow(Bundle args, int showFlags) {
        super.onShow(args, showFlags);
        sheetVisible = true;
        sessionGen.incrementAndGet();
        screenContext = "";
        screenJpegBase64 = "";
        attachScreenNext = false;
        conversation = new JSONArray();
        NexaAndroidBridge.stopSpeaking();
        NexaAndroidBridge.setTtsDoneListener(() -> {
            if (sheetVisible && liveMode && !listening) {
                mainHandler.postDelayed(() -> {
                    if (sheetVisible && liveMode && !listening) startListening();
                }, 350);
            }
        });
        refreshDynamicHeaderAndChips();
        setUiStatus("Listening\u2026");
        if (outputView != null) {
            outputView.setText("Listening\u2026 speak your command, or tap Screen / Camera / Live.");
        }
        startListening();
    }

    @Override
    public void onHide() {
        sheetVisible = false;
        sessionGen.incrementAndGet();
        NexaAndroidBridge.setOverlayPcListener(null);
        NexaAndroidBridge.setTtsDoneListener(null);
        stopListening();
        super.onHide();
    }

    @Override
    public void onDestroy() {
        sheetVisible = false;
        sessionGen.incrementAndGet();
        NexaAndroidBridge.setOverlayPcListener(null);
        NexaAndroidBridge.setTtsDoneListener(null);
        stopListening();
        executor.shutdownNow();
        super.onDestroy();
    }

    @Override
    public void onHandleAssist(AssistState state) {
        super.onHandleAssist(state);
        try {
            AssistStructure structure = state != null ? state.getAssistStructure() : null;
            if (structure == null) return;
            StringBuilder sb = new StringBuilder();
            int winCount = Math.min(structure.getWindowNodeCount(), 3);
            for (int i = 0; i < winCount; i++) {
                AssistStructure.WindowNode wn = structure.getWindowNodeAt(i);
                if (wn != null && wn.getRootViewNode() != null) {
                    collectStructureText(wn.getRootViewNode(), sb, 0);
                }
            }
            screenContext = sb.toString().trim();
        } catch (Throwable ignored) {}
    }

    @Override
    public void onHandleScreenshot(Bitmap screenshot) {
        super.onHandleScreenshot(screenshot);
        if (screenshot == null) return;
        executor.execute(() -> {
            try {
                byte[] jpeg = NexaAndroidBridge.compressBitmapToJpeg(screenshot, 960, 74);
                if (jpeg != null && jpeg.length > 0) {
                    screenJpegBase64 = Base64.encodeToString(jpeg, Base64.NO_WRAP);
                }
            } catch (Throwable ignored) {}
        });
    }

    private static void collectStructureText(AssistStructure.ViewNode node, StringBuilder sb, int depth) {
        if (node == null || depth > 14 || sb.length() > 2400) return;
        CharSequence text = node.getText();
        if (text != null && text.length() > 0) {
            String t = text.toString().replace('\n', ' ').trim();
            if (!t.isEmpty()) sb.append(t).append(" | ");
        } else {
            CharSequence desc = node.getContentDescription();
            if (desc != null && desc.length() > 0) {
                String d = desc.toString().replace('\n', ' ').trim();
                if (!d.isEmpty()) sb.append(d).append(" | ");
            }
        }
        int children = node.getChildCount();
        for (int i = 0; i < children && sb.length() <= 2400; i++) {
            collectStructureText(node.getChildAt(i), sb, depth + 1);
        }
    }

    private void setUiStatus(String status) {
        mainHandler.post(() -> {
            if (statusPill != null) statusPill.setText(status);
            if (micBtn != null) micBtn.setText(listening ? "Stop" : "Mic");
        });
    }

    private void setUiOutput(String text) {
        mainHandler.post(() -> {
            if (outputView != null) outputView.setText(text);
            if (outputScroll != null) outputScroll.post(() -> outputScroll.fullScroll(View.FOCUS_DOWN));
        });
    }

    private void startListening() {
        Context ctx = getContext();
        if (ctx.checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            setUiStatus("Mic permission needed");
            setUiOutput("Opening Nexa to grant microphone permission\u2026");
            launchFullApp("");
            return;
        }
        NexaAndroidBridge.stopSpeaking();
        mainHandler.post(() -> {
            try {
                if (recognizer != null) {
                    recognizer.destroy();
                    recognizer = null;
                }
                recognizer = NexaAndroidBridge.createSystemSpeechRecognizer(ctx);
                if (recognizer == null) {
                    setUiStatus("Type a command");
                    setUiOutput("Voice recognizer unavailable — type your command below.");
                    return;
                }
                recognizer.setRecognitionListener(new RecognitionListener() {
                    @Override public void onReadyForSpeech(Bundle params) {
                        listening = true;
                        setUiStatus(liveMode ? "Live \u00B7 Listening\u2026" : "Listening\u2026");
                    }
                    @Override public void onBeginningOfSpeech() {}
                    @Override public void onRmsChanged(float rmsdB) {}
                    @Override public void onBufferReceived(byte[] buffer) {}
                    @Override public void onEndOfSpeech() {
                        listening = false;
                        setUiStatus("Processing\u2026");
                    }
                    @Override public void onError(int error) {
                        listening = false;
                        setUiStatus("Tap Mic or type");
                        if (error == SpeechRecognizer.ERROR_NO_MATCH || error == SpeechRecognizer.ERROR_SPEECH_TIMEOUT) {
                            setUiOutput("Didn't catch that. Tap Mic to speak again or type below.");
                        } else {
                            setUiOutput("Voice input paused (code " + error + "). Tap Mic or type below.");
                        }
                    }
                    @Override public void onResults(Bundle results) {
                        listening = false;
                        ArrayList<String> list = results != null
                                ? results.getStringArrayList(SpeechRecognizer.RESULTS_RECOGNITION) : null;
                        String heard = (list != null && !list.isEmpty()) ? list.get(0).trim() : "";
                        if (heard.isEmpty()) {
                            setUiStatus("Tap Mic");
                            return;
                        }
                        handleCommand(heard);
                    }
                    @Override public void onPartialResults(Bundle partialResults) {
                        ArrayList<String> list = partialResults != null
                                ? partialResults.getStringArrayList(SpeechRecognizer.RESULTS_RECOGNITION) : null;
                        if (list != null && !list.isEmpty() && !TextUtils.isEmpty(list.get(0))) {
                            setUiOutput("\u201C" + list.get(0) + "\u201D");
                        }
                    }
                    @Override public void onEvent(int eventType, Bundle params) {}
                });
                Intent intent = new Intent(RecognizerIntent.ACTION_RECOGNIZE_SPEECH);
                intent.putExtra(RecognizerIntent.EXTRA_LANGUAGE_MODEL, RecognizerIntent.LANGUAGE_MODEL_FREE_FORM);
                intent.putExtra(RecognizerIntent.EXTRA_PARTIAL_RESULTS, true);
                intent.putExtra(RecognizerIntent.EXTRA_MAX_RESULTS, 1);
                listening = true;
                setUiStatus(liveMode ? "Live \u00B7 Listening\u2026" : "Listening\u2026");
                recognizer.startListening(intent);
            } catch (Throwable t) {
                listening = false;
                setUiStatus("Ready");
                setUiOutput("Voice start error: " + t.getMessage());
            }
        });
    }

    private void stopListening() {
        listening = false;
        mainHandler.post(() -> {
            if (recognizer != null) {
                try {
                    recognizer.stopListening();
                    recognizer.destroy();
                } catch (Throwable ignored) {}
                recognizer = null;
            }
            if (micBtn != null) micBtn.setText("Mic");
        });
    }

    private void submitTyped() {
        if (inputField == null) return;
        String text = inputField.getText() != null ? inputField.getText().toString().trim() : "";
        if (text.isEmpty()) return;
        inputField.setText("");
        stopListening();
        handleCommand(text);
    }

    private static boolean mentionsScreen(String prompt) {
        if (prompt == null) return false;
        String low = prompt.toLowerCase(Locale.ROOT);
        return low.contains("screen") || low.contains("this page") || low.contains("what's on")
                || low.contains("what is on") || low.contains("summarize this") || low.contains("read this");
    }

    private void handleCommand(String prompt) {
        Context ctx = getContext();
        final int gen = sessionGen.incrementAndGet();
        setUiStatus("Working\u2026");
        setUiOutput("\u201C" + prompt + "\u201D");

        // 1. Instant fast on-device phone & PC toggle command (zero latency, works offline).
        String fast = NexaAndroidBridge.executeFastVoiceCommand(ctx, prompt);
        if (fast != null) {
            boolean autoDismiss = fast.startsWith("OK_LAUNCH:");
            String msg = autoDismiss ? fast.substring("OK_LAUNCH:".length()).trim()
                    : (fast.startsWith("OK:") ? fast.substring(3).trim()
                    : (fast.startsWith("ERR:") ? fast.substring(4).trim() : fast));
            setUiStatus(fast.startsWith("ERR:") ? "Error" : "Done");
            setUiOutput("\u201C" + prompt + "\u201D\n\n" + msg);
            SharedPreferences prefs = NexaAndroidBridge.assistantPrefs(ctx);
            if (prefs.getBoolean("speakReplies", true)) {
                NexaAndroidBridge.speakText(ctx, msg);
            }
            if (autoDismiss && !liveMode) {
                mainHandler.postDelayed(this::hide, 650);
            }
            return;
        }

        boolean wantScreen = attachScreenNext || mentionsScreen(prompt);
        attachScreenNext = false;
        refreshDynamicHeaderAndChips();
        String imgB64 = wantScreen ? screenJpegBase64 : "";
        dispatchPromptWithOptionalImage(ctx, gen, prompt, imgB64, wantScreen);
    }

    private void dispatchPromptWithOptionalImage(Context ctx, int gen, String prompt, String jpegBase64, boolean includeScreenText) {
        SharedPreferences prefs = NexaAndroidBridge.assistantPrefs(ctx);
        String baseUrl = prefs.getString("aiBaseUrl", "").trim();
        String apiKey = prefs.getString("aiApiKey", "").trim();
        String model = prefs.getString("aiModel", "").trim();
        boolean speak = prefs.getBoolean("speakReplies", true);

        // 2. Full multi-step On-Device AI / Nexa AI Pro tool-calling agent loop.
        if (!baseUrl.isEmpty() && !apiKey.isEmpty() && !model.isEmpty()) {
            setUiStatus("Thinking\u2026");
            executor.execute(() -> runOverlayAi(ctx, gen, baseUrl, apiKey, model, prompt, jpegBase64, includeScreenText, speak));
            return;
        }

        // 3. In-process live PC relay when paired & online (stays floating over current app!).
        if (NexaAndroidBridge.isPcOnline()) {
            setUiStatus("Asking PC\u2026");
            NexaAndroidBridge.setOverlayPcListener((status, text, done) -> {
                if (gen != sessionGen.get()) return;
                if (!status.isEmpty()) setUiStatus(status);
                if (!text.isEmpty()) {
                    setUiOutput("\u201C" + prompt + "\u201D\n\n" + text);
                }
                if (done) {
                    NexaAndroidBridge.setOverlayPcListener(null);
                    if (speak && !text.isEmpty()) NexaAndroidBridge.speakText(ctx, text);
                }
            });
            if (jpegBase64 != null && !jpegBase64.isEmpty()) {
                try {
                    File f = new File(ctx.getCacheDir(), "nexa_overlay_" + System.currentTimeMillis() + ".jpg");
                    try (FileOutputStream fos = new FileOutputStream(f)) {
                        fos.write(Base64.decode(jpegBase64, Base64.DEFAULT));
                    }
                    NexaAndroidBridge.requestPcImageFromOverlay(prompt, f.getAbsolutePath());
                } catch (Throwable t) {
                    NexaAndroidBridge.requestPcFromOverlay(prompt);
                }
            } else {
                String enriched = (includeScreenText && !screenContext.isEmpty())
                        ? (prompt + "\n\n[Phone screen text]: " + screenContext)
                        : prompt;
                NexaAndroidBridge.requestPcFromOverlay(enriched);
            }
            return;
        }

        // 4. Fallback: open full Nexa app (for pairing or adding an AI key).
        launchFullApp(prompt);
    }

    private static final class ParsedToolCall {
        final String id;
        final String name;
        final JSONObject args;
        ParsedToolCall(String id, String name, JSONObject args) {
            this.id = id;
            this.name = name;
            this.args = args;
        }
    }

    private static List<ParsedToolCall> parseTextToolCalls(String text) {
        List<ParsedToolCall> out = new ArrayList<>();
        if (text == null || text.isEmpty()) return out;
        Pattern tagPat = Pattern.compile("<(?:tool_call|tool_use|\\|tool_call\\|)>(.*?)</(?:tool_call|tool_use|\\|tool_call\\|)>", Pattern.DOTALL);
        Matcher m = tagPat.matcher(text);
        while (m.find()) tryParseCallJson(m.group(1), out);
        if (!out.isEmpty()) return out;

        Pattern fencePat = Pattern.compile("```(?:json|tool_call)?\\s*(\\{.*?\\})\\s*```", Pattern.DOTALL);
        Matcher fm = fencePat.matcher(text);
        while (fm.find()) tryParseCallJson(fm.group(1), out);
        if (!out.isEmpty()) return out;

        String tr = text.trim();
        if (tr.startsWith("{") && tr.endsWith("}")) tryParseCallJson(tr, out);
        return out;
    }

    private static void tryParseCallJson(String raw, List<ParsedToolCall> out) {
        try {
            String cleaned = raw.trim().replaceAll(",\\s*([}\\]])", "$1");
            JSONObject o = new JSONObject(cleaned);
            String name = o.optString("name", "").trim();
            if (!KNOWN_TOOLS.contains(name)) return;
            JSONObject args = o.optJSONObject("arguments");
            if (args == null && o.has("arguments") && o.opt("arguments") instanceof String) {
                args = new JSONObject(o.optString("arguments"));
            }
            if (args == null) args = new JSONObject();
            out.add(new ParsedToolCall("txt_" + (out.size() + 1), name, args));
        } catch (Throwable ignored) {}
    }

    private static boolean needsContinuation(String finishReason, String content) {
        if ("length".equals(finishReason)) return true;
        String t = content != null ? content.trim() : "";
        if (t.contains("<tool_call") || t.contains("<tool_use") || t.contains("[TOOL_CALLS]")) return true;
        if (t.endsWith("?")) return false;
        return t.length() < 240 && Pattern.compile(
                "(?i)(?:^|\\n)(?:(?:let me|i(?:'ll| will| am going to)|now i(?:'ll| will))\\s+"
                        + "(?:open|check|tap|click|type|scroll|inspect|call|send|turn|set|search|take)\\b.*)$")
                .matcher(t).find();
    }

    private static String stripBrokenToolMarkup(String text) {
        if (text == null) return "";
        int cut = text.indexOf("<tool_call");
        int u = text.indexOf("<tool_use");
        int b = text.indexOf("[TOOL_CALLS]");
        if (u >= 0 && (cut < 0 || u < cut)) cut = u;
        if (b >= 0 && (cut < 0 || b < cut)) cut = b;
        return cut >= 0 ? text.substring(0, cut).trim() : text.trim();
    }

    private void runOverlayAi(Context ctx, int gen, String baseUrl, String apiKey, String model,
                              String prompt, String jpegBase64, boolean includeScreenText, boolean speak) {
        try {
            String endpoint = baseUrl.endsWith("/chat/completions") ? baseUrl
                    : (baseUrl.endsWith("/") ? (baseUrl + "chat/completions") : (baseUrl + "/chat/completions"));

            if (conversation.length() == 0) {
                String sys = "You are Nexa, a Gemini-class Android system assistant floating over the user's current screen. "
                        + "Use your phone_* (and pc_control when available) tools immediately instead of giving manual steps. "
                        + "Work in an Observe -> Act -> Verify loop and complete every step before answering. "
                        + "For visual requests, call phone_camera_snapshot and describe only objective visible details. "
                        + "Keep final replies concise and speech-friendly (1-3 short sentences).";
                conversation.put(new JSONObject().put("role", "system").put("content", sys));
            }

            String userText = prompt;
            if ((includeScreenText || !screenContext.isEmpty()) && !screenContext.isEmpty()) {
                userText = prompt + "\n\n[Current foreground screen text]: " + screenContext;
            }
            if (jpegBase64 != null && !jpegBase64.isEmpty()) {
                JSONArray parts = new JSONArray();
                parts.put(new JSONObject().put("type", "text").put("text", userText));
                parts.put(new JSONObject().put("type", "image_url")
                        .put("image_url", new JSONObject().put("url", "data:image/jpeg;base64," + jpegBase64)));
                conversation.put(new JSONObject().put("role", "user").put("content", parts));
            } else {
                conversation.put(new JSONObject().put("role", "user").put("content", userText));
            }
            while (conversation.length() > 18) {
                conversation.remove(1);
            }

            JSONArray tools = NexaAndroidBridge.buildOverlayToolSchemas();
            int continuations = 0;

            for (int round = 1; round <= MAX_AI_ROUNDS; round++) {
                if (gen != sessionGen.get()) return;
                JSONObject payload = new JSONObject();
                payload.put("model", model);
                payload.put("messages", conversation);
                payload.put("tools", tools);
                payload.put("tool_choice", "auto");
                payload.put("stream", false);

                HttpURLConnection conn = (HttpURLConnection) new URL(endpoint).openConnection();
                conn.setRequestMethod("POST");
                conn.setConnectTimeout(15000);
                conn.setReadTimeout(40000);
                conn.setDoOutput(true);
                conn.setRequestProperty("Content-Type", "application/json");
                conn.setRequestProperty("Authorization", "Bearer " + apiKey);
                byte[] bytes = payload.toString().getBytes(StandardCharsets.UTF_8);
                try (OutputStream os = conn.getOutputStream()) {
                    os.write(bytes);
                }
                int code = conn.getResponseCode();
                InputStream is = code >= 200 && code < 300 ? conn.getInputStream() : conn.getErrorStream();
                StringBuilder resp = new StringBuilder();
                if (is != null) {
                    try (BufferedReader br = new BufferedReader(new InputStreamReader(is, StandardCharsets.UTF_8))) {
                        String line;
                        while ((line = br.readLine()) != null) resp.append(line);
                    }
                }
                if (gen != sessionGen.get()) return;
                if (code < 200 || code >= 300) {
                    setUiStatus("AI Error");
                    setUiOutput("AI request failed (HTTP " + code + "). Tap App to check AI settings.");
                    return;
                }

                JSONObject root = new JSONObject(resp.toString());
                JSONArray choices = root.optJSONArray("choices");
                if (choices == null || choices.length() == 0) {
                    setUiStatus("Error");
                    setUiOutput("AI returned an empty response.");
                    return;
                }
                JSONObject choice = choices.getJSONObject(0);
                String finishReason = choice.optString("finish_reason", "");
                JSONObject msg = choice.optJSONObject("message");
                if (msg == null) msg = new JSONObject();
                String content = msg.optString("content", "");

                List<ParsedToolCall> calls = new ArrayList<>();
                JSONArray nativeCalls = msg.optJSONArray("tool_calls");
                if (nativeCalls != null) {
                    for (int i = 0; i < nativeCalls.length(); i++) {
                        JSONObject tc = nativeCalls.optJSONObject(i);
                        if (tc == null) continue;
                        JSONObject fn = tc.optJSONObject("function");
                        if (fn == null) continue;
                        String name = fn.optString("name", "").trim();
                        if (name.isEmpty()) continue;
                        JSONObject args = new JSONObject();
                        Object rawArgs = fn.opt("arguments");
                        if (rawArgs instanceof JSONObject) {
                            args = (JSONObject) rawArgs;
                        } else if (rawArgs instanceof String && !((String) rawArgs).trim().isEmpty()) {
                            try { args = new JSONObject((String) rawArgs); } catch (Throwable ignored) {}
                        }
                        String id = tc.optString("id", "call_" + round + "_" + (i + 1));
                        calls.add(new ParsedToolCall(id, name, args));
                    }
                }

                boolean usedTextTools = false;
                if (calls.isEmpty() && !content.isEmpty()) {
                    calls = parseTextToolCalls(content);
                    usedTextTools = !calls.isEmpty();
                }

                if (calls.isEmpty()) {
                    if (continuations < MAX_CONTINUATIONS && round < MAX_AI_ROUNDS && needsContinuation(finishReason, content)) {
                        continuations++;
                        conversation.put(new JSONObject().put("role", "assistant").put("content", content));
                        conversation.put(new JSONObject().put("role", "user").put("content",
                                "Continue and invoke the required tool now, or finish your concise final reply if done."));
                        setUiStatus("Continuing\u2026");
                        continue;
                    }
                    String reply = stripBrokenToolMarkup(content);
                    if (reply.isEmpty()) reply = "Done.";
                    conversation.put(new JSONObject().put("role", "assistant").put("content", reply));
                    setUiStatus(liveMode ? "Live \u00B7 Ready" : "Done");
                    setUiOutput("\u201C" + prompt + "\u201D\n\n" + reply);
                    if (speak) NexaAndroidBridge.speakText(ctx, reply);
                    return;
                }

                continuations = 0;
                String capturedCamB64 = null;
                if (usedTextTools) {
                    conversation.put(new JSONObject().put("role", "assistant").put("content", content));
                    StringBuilder results = new StringBuilder();
                    for (ParsedToolCall call : calls) {
                        setUiStatus("Running " + call.name + "\u2026");
                        String res = NexaAndroidBridge.executeToolJson(ctx, call.name, call.args);
                        if ("phone_camera_snapshot".equals(call.name) && res != null && res.startsWith("OK_B64:")) {
                            capturedCamB64 = res.substring(7);
                            results.append("[phone_camera_snapshot ok]: Captured camera photo (attached).\n");
                        } else {
                            results.append("[").append(call.name).append("]: ").append(res).append("\n");
                        }
                    }
                    if (capturedCamB64 != null) {
                        JSONArray parts = new JSONArray();
                        parts.put(new JSONObject().put("type", "text").put("text", results.toString().trim()));
                        parts.put(new JSONObject().put("type", "image_url")
                                .put("image_url", new JSONObject().put("url", "data:image/jpeg;base64," + capturedCamB64)));
                        conversation.put(new JSONObject().put("role", "user").put("content", parts));
                    } else {
                        conversation.put(new JSONObject().put("role", "user").put("content", results.toString().trim()));
                    }
                } else {
                    conversation.put(msg);
                    for (ParsedToolCall call : calls) {
                        setUiStatus("Running " + call.name + "\u2026");
                        String res = NexaAndroidBridge.executeToolJson(ctx, call.name, call.args);
                        if ("phone_camera_snapshot".equals(call.name) && res != null && res.startsWith("OK_B64:")) {
                            capturedCamB64 = res.substring(7);
                            conversation.put(new JSONObject()
                                    .put("role", "tool")
                                    .put("tool_call_id", call.id)
                                    .put("content", "Captured phone camera JPEG image (attached in next user message)."));
                        } else {
                            conversation.put(new JSONObject()
                                    .put("role", "tool")
                                    .put("tool_call_id", call.id)
                                    .put("content", res != null ? res : ""));
                        }
                    }
                    if (capturedCamB64 != null) {
                        JSONArray parts = new JSONArray();
                        parts.put(new JSONObject().put("type", "text").put("text", "Here is the captured phone camera frame."));
                        parts.put(new JSONObject().put("type", "image_url")
                                .put("image_url", new JSONObject().put("url", "data:image/jpeg;base64," + capturedCamB64)));
                        conversation.put(new JSONObject().put("role", "user").put("content", parts));
                    }
                }
                setUiStatus("Thinking\u2026");
            }
            setUiStatus("Done");
            setUiOutput("\u201C" + prompt + "\u201D\n\nCompleted on-device tool steps.");
        } catch (Throwable t) {
            setUiStatus("Error");
            setUiOutput("Could not reach AI: " + t.getMessage());
        }
    }

    private void launchFullApp(String query) {
        try {
            Context ctx = getContext();
            Intent intent = new Intent(ctx, NexaActivity.class);
            intent.setAction(Intent.ACTION_ASSIST);
            intent.putExtra("nexa.assist", true);
            if (query != null && !query.isEmpty()) {
                intent.putExtra("nexa.query", query);
            }
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_SINGLE_TOP);
            ctx.startActivity(intent);
        } catch (Throwable ignored) {}
        hide();
    }
}
