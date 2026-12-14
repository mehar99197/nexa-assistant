package org.nexa.phone;

import android.Manifest;
import android.app.assist.AssistStructure;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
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
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.inputmethod.EditorInfo;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * Gemini-style floating bottom-sheet overlay for Nexa Assistant.
 * Triggered system-wide via corner-swipe, long-press Home, or long-press Power over ANY app,
 * without closing the foreground app so Nexa can inspect and control it directly.
 */
public class NexaVoiceInteractionSession extends VoiceInteractionSession {
    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private final ExecutorService executor = Executors.newSingleThreadExecutor();
    private SpeechRecognizer recognizer;
    private boolean listening = false;
    private String screenContext = "";

    private TextView statusPill;
    private TextView outputView;
    private EditText inputField;
    private TextView micBtn;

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
        sheet.setPadding(dp(18), dp(14), dp(18), dp(18));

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
        handleLp.bottomMargin = dp(12);
        sheet.addView(handle, handleLp);

        // Header row: Brand + Status + Open App + Close
        LinearLayout header = new LinearLayout(ctx);
        header.setOrientation(LinearLayout.HORIZONTAL);
        header.setGravity(Gravity.CENTER_VERTICAL);

        TextView title = new TextView(ctx);
        title.setText("\u2726 Nexa");
        title.setTextColor(Color.parseColor("#38BDF8"));
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 17);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        header.addView(title);

        statusPill = new TextView(ctx);
        statusPill.setText("Listening\u2026");
        statusPill.setTextColor(Color.parseColor("#E2E8F0"));
        statusPill.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        GradientDrawable pillBg = new GradientDrawable();
        pillBg.setColor(Color.parseColor("#2438BDF8"));
        pillBg.setCornerRadius(dp(12));
        statusPill.setBackground(pillBg);
        statusPill.setPadding(dp(10), dp(4), dp(10), dp(4));
        LinearLayout.LayoutParams pillLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        pillLp.leftMargin = dp(10);
        header.addView(statusPill, pillLp);

        View spacer = new View(ctx);
        header.addView(spacer, new LinearLayout.LayoutParams(0, 1, 1f));

        TextView openAppBtn = makeChipButton(ctx, "Open App", "#1E293B", "#E2E8F0");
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
        ScrollView scroll = new ScrollView(ctx);
        LinearLayout.LayoutParams scrollLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        scrollLp.topMargin = dp(12);
        scrollLp.bottomMargin = dp(12);
        scroll.setVerticalScrollBarEnabled(false);

        outputView = new TextView(ctx);
        outputView.setText("Speak a command — e.g. \"Open WhatsApp\", \"Turn on flashlight\", \"Call Mom\", \"Scroll down\"…");
        outputView.setTextColor(Color.parseColor("#F1F5F9"));
        outputView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        outputView.setLineSpacing(dp(3), 1.0f);
        outputView.setMaxLines(8);
        scroll.addView(outputView);
        sheet.addView(scroll, scrollLp);

        // Input row: EditText + Send + Mic
        LinearLayout inputRow = new LinearLayout(ctx);
        inputRow.setOrientation(LinearLayout.HORIZONTAL);
        inputRow.setGravity(Gravity.CENTER_VERTICAL);

        inputField = new EditText(ctx);
        inputField.setHint("Ask Nexa or control phone…");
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
        LinearLayout.LayoutParams sendLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        sendLp.leftMargin = dp(8);
        sendBtn.setOnClickListener(v -> submitTyped());
        inputRow.addView(sendBtn, sendLp);

        micBtn = makeChipButton(ctx, "Mic", "#0EA5E9", "#FFFFFF");
        LinearLayout.LayoutParams micLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        micLp.leftMargin = dp(6);
        micBtn.setOnClickListener(v -> {
            if (listening) {
                stopListening();
            } else {
                startListening();
            }
        });
        inputRow.addView(micBtn, micLp);

        sheet.addView(inputRow);
        return backdrop;
    }

    private TextView makeChipButton(Context ctx, String label, String bgHex, String fgHex) {
        TextView tv = new TextView(ctx);
        tv.setText(label);
        tv.setTextColor(Color.parseColor(fgHex));
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        tv.setTypeface(Typeface.DEFAULT_BOLD);
        tv.setGravity(Gravity.CENTER);
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(Color.parseColor(bgHex));
        bg.setCornerRadius(dp(16));
        tv.setBackground(bg);
        tv.setPadding(dp(12), dp(8), dp(12), dp(8));
        return tv;
    }

    @Override
    public void onShow(Bundle args, int showFlags) {
        super.onShow(args, showFlags);
        screenContext = "";
        NexaAndroidBridge.stopSpeaking();
        setUiStatus("Listening\u2026");
        if (outputView != null) {
            outputView.setText("Listening… speak your command.");
        }
        startListening();
    }

    @Override
    public void onHide() {
        stopListening();
        super.onHide();
    }

    @Override
    public void onDestroy() {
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
        });
    }

    private void startListening() {
        Context ctx = getContext();
        if (ctx.checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            setUiStatus("Mic permission needed");
            setUiOutput("Opening Nexa to grant microphone permission…");
            launchFullApp("");
            return;
        }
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
                        setUiStatus("Listening\u2026");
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
                setUiStatus("Listening\u2026");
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

    private void handleCommand(String prompt) {
        Context ctx = getContext();
        setUiStatus("Working\u2026");
        setUiOutput("\u201C" + prompt + "\u201D");

        // 1. Instant fast on-device phone control (works with zero latency and zero API keys).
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
            if (autoDismiss) {
                mainHandler.postDelayed(this::hide, 650);
            }
            return;
        }

        // 2. Check if On-Device AI is configured for direct answers & screen Q&A in the overlay.
        SharedPreferences prefs = NexaAndroidBridge.assistantPrefs(ctx);
        String baseUrl = prefs.getString("aiBaseUrl", "").trim();
        String apiKey = prefs.getString("aiApiKey", "").trim();
        String model = prefs.getString("aiModel", "").trim();
        boolean speak = prefs.getBoolean("speakReplies", true);

        if (!baseUrl.isEmpty() && !apiKey.isEmpty() && !model.isEmpty()) {
            setUiStatus("Thinking\u2026");
            executor.execute(() -> runOverlayAi(ctx, baseUrl, apiKey, model, prompt, speak));
            return;
        }

        // 3. Otherwise hand off cleanly to the full Nexa app (connected PC or setup).
        launchFullApp(prompt);
    }

    private void runOverlayAi(Context ctx, String baseUrl, String apiKey, String model, String prompt, boolean speak) {
        try {
            String endpoint = baseUrl.endsWith("/") ? (baseUrl + "chat/completions") : (baseUrl + "/chat/completions");
            JSONObject payload = new JSONObject();
            payload.put("model", model);
            payload.put("temperature", 0.3);
            JSONArray msgs = new JSONArray();
            String sys = "You are Nexa, a concise Android voice assistant floating over the user's current screen. "
                    + "Answer directly and clearly in 1-3 short sentences suitable for speech.";
            if (!screenContext.isEmpty()) {
                sys += "\nVisible text on the user's current screen: " + screenContext;
            }
            msgs.put(new JSONObject().put("role", "system").put("content", sys));
            msgs.put(new JSONObject().put("role", "user").put("content", prompt));
            payload.put("messages", msgs);

            HttpURLConnection conn = (HttpURLConnection) new URL(endpoint).openConnection();
            conn.setRequestMethod("POST");
            conn.setConnectTimeout(15000);
            conn.setReadTimeout(30000);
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
            if (code < 200 || code >= 300) {
                setUiStatus("AI Error");
                setUiOutput("AI request failed (HTTP " + code + "). Tap Open App to check AI settings.");
                return;
            }
            JSONObject root = new JSONObject(resp.toString());
            JSONArray choices = root.optJSONArray("choices");
            String reply = "";
            if (choices != null && choices.length() > 0) {
                JSONObject msg = choices.getJSONObject(0).optJSONObject("message");
                if (msg != null) reply = msg.optString("content", "").trim();
            }
            if (reply.isEmpty()) reply = "Done.";
            setUiStatus("Done");
            setUiOutput("\u201C" + prompt + "\u201D\n\n" + reply);
            if (speak) NexaAndroidBridge.speakText(ctx, reply);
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
