# Nexa Live (Live Mode) — Architecture & Interface Specification

**Date:** 2026-12-18
**Status:** Approved for parallel implementation (Phases 1–5 + Continuous Integrator)
**Target Platforms:** Linux (unfrozen from 1.0.2 via `NEXA_LINUX_UNFREEZE=1`) & Windows x64

## 1. Goal & Scope

Add **Nexa Live** (`Live Mode`) — a real-time, voice-and-text desktop co-pilot inspired by ChatGPT Skydive — while preserving **100%** of existing Nexa functionality (Mission Control, MainWindow, Voice/Wake-Word/ZipVoice, Android bridge, Web Remote, Playwright, AT-SPI/UIA, Camera, Hardcore Mode, 179+ providers).

### Locked Product Decisions
1. **Branding:** **Nexa Live** (`Live Mode`) — toolbar **Live** pill, `Settings → Live Mode`, voice triggers (`"live mode"`, `"start live mode"`, `"exit live mode"`, `"guide mode"`, `"act mode"`, `"do it for me"`).
2. **Platforms:** Both **Linux** (GNOME Wayland/X11, explicitly unfrozen) and **Windows x64** (`#ifdef Q_OS_WIN` / `#ifdef Q_OS_UNIX`).
3. **Hybrid Dual-Engine:**
   - **Native Gemini Live API WebSocket** (`core/ai/ILiveSession` + `GeminiLiveSession`) when a Gemini API key is configured — live 16 kHz PCM mic audio + adaptive live screen JPEG frames + function calling + native low-latency 24 kHz audio output (with optional toggle to use Nexa's own ZipVoice/Piper TTS). Clean `ILiveSession` interface ready for OpenAI Realtime API later.
   - **Universal High-Speed Computer-Use Engine** working seamlessly across **all** existing Nexa providers (`agy`, `opencode`, `Codex`, `Claude Code`, APIs, local models) via continuous in-RAM screen capture, batched multi-step GUI actions (`screen_act`), auto post-action frame+a11y return, and live mid-run steering.
   - **Auto-routing + HUD toggle:** Auto-selects Gemini Live when a Gemini API key is present; falls back seamlessly to Universal High-Speed Engine on the active provider otherwise, with a quick engine toggle in the HUD and `Settings → Live Mode`.
4. **Floating HUD Bar (`app/LiveHudBar`):** Global shortcut (`Ctrl+Space`, customizable via `GlobalShortcuts`) or toolbar **Live** pill hides/collapses `MainWindow` into a draggable always-on-top bar (top-center default, wearing Nexa's active `ThemeTokens`/`ThemeChrome`) with live waveform, `Ctrl+D` voice↔text switch, `Act | Guide` toggle, engine badge, live status ticker, inline **Approve / Deny** bar, inline **Paused — [Resume] [Stop]** takeover bar, Stop button, and **Expand** back to Mission Control.
5. **Click-Through Visual Overlay & Guide Mode (`ui/OverlayScene`, `ui/OverlayPainter`, `app/LiveOverlayWindow`, `system/a11y/OverlayTools`):** Transparent, non-focus-stealing, click-through overlay rendering highlight boxes, arrows, circles, text callouts, simple path sketches, live click ripples/drag trails, and a subtle live-watch border glow. In **`Guide`** mode, all input tools are strictly withheld (annotations + speech only); saying *"do it for me"* switches to **`Act`** and acts on the highlighted target.
6. **Privacy & Activation:** Strictly **OFF** at app startup. Summoning Live Mode automatically starts continuous screen watching (clearly indicated by the live-watch border glow + HUD live badge) and readies voice/text input; pausing or exiting stops both immediately.
7. **Smart Live Safeguards (`core/live/LiveSafety` + `PolicyEngine`):** Auto-executes supervised local GUI navigation (clicks, typing, scrolling, dragging, overlays, switching apps) at full speed while watched live; pauses for inline HUD **Approve / Deny** (plus voice `"approve"`/`"deny"`) before irreversible or sensitive actions (deleting files, root/destructive shell commands, sending emails/messages/posts, financial/payment/submit actions).
8. **Mid-Task Steering & Mouse Takeover:** Speaking or typing mid-run steers the active task live instead of cancelling. Deliberate physical mouse movement (> threshold away from Nexa's synthetic pointer) immediately pauses the run with a `[Resume] [Stop]` HUD pill (disabled while Hardcore Mode is locked); `Esc×2` within 1 s, Stop button, or `"stop"` halts immediately.
9. **Mission Control Coordination:** Live Mode registers as a live task in `MissionControl` (preserving full transcript and `audit.jsonl` when expanded back). Background non-GUI tasks (code, phone, Playwright) continue concurrently; competing desktop-GUI tasks queue until Live Mode yields.

---

## 2. Layering & Dependency Rules (Strict)

- `ui` → `Qt6::Widgets` ONLY (zero `core/` or `system/` includes).
- `core` → `Qt6::Core`, `Qt6::Network`, `Qt6::WebSockets` (zero `Qt6::Widgets`, zero `system/`).
- `system` → `core`, `proto`, `Qt6::Gui`, `Qt6::Multimedia` (zero `ui/`, zero `app/`).
- `voice` → `core`, `Qt6::Multimedia`, `Qt6::TextToSpeech`.
- `app` → `core`, `account`, `system`, `voice`, `remote`, `ui`, `Qt6::Widgets`.
- All targets compile with `-Wall -Wextra -Wpedantic -Wno-missing-field-initializers`, `QT_NO_URL_CAST_FROM_STRING`, `QT_NO_NARROWING_CONVERSIONS_IN_CONNECT`, C++20, no exceptions (`Result<T>`), `namespace nexa {}`.

---

## 3. Shared C++ Interface Contracts

All 6 parallel agents MUST conform to these exact header signatures so components link cleanly without rework.

### 3.1 `core/config/Config.h` — `LiveConfig` (owned by Integrator)
```cpp
struct LiveConfig {
    QString engine{QStringLiteral("auto")};             // auto | gemini-live | active-provider
    QString geminiModel{QStringLiteral("gemini-2.5-flash-native-audio-preview-12-2025")};
    QString geminiVoice{QStringLiteral("Aoede")};       // Aoede | Puck | Charon | Kore | Fenrir
    bool useNexaVoice{false};                           // route Gemini Live speech via Nexa TTS/ZipVoice
    bool smartSafeguards{true};                         // auto-run supervised GUI nav; confirm risky/irreversible
    bool mouseTakeover{true};                           // auto-pause on deliberate physical mouse movement
    int mouseTakeoverPx{48};                            // physical pixel distance threshold
    bool watchBorderGlow{true};                         // subtle monitor border glow while live watching
    int maxFps{2};                                      // 1..5 adaptive frame stream cap
    QString defaultMode{QStringLiteral("act")};         // act | guide

    QJsonObject toJson() const;
    static LiveConfig fromJson(const QJsonObject &json);
    bool operator==(const LiveConfig &) const = default;
};
// Added as `LiveConfig live;` field on `struct Config`.
```

### 3.2 `system/screen/IScreenStream.h` (Phase 1)
```cpp
namespace nexa {

struct ScreenFrame {
    QByteArray jpeg;
    QImage image;
    QSize imageSize;
    QSize realSize;
    double scale{1.0};
    qint64 timestampMs{0};
    double changeScore{0.0};        // 0.0 (identical) .. 1.0 (completely changed)
    QRect dirtyRect;                // bounding rect of changed region in image coordinates
    quint64 sequence{0};
};

class IScreenStream : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    virtual bool start(int maxFps = 2) = 0;
    virtual void stop() = 0;
    virtual bool isRunning() const = 0;
    virtual std::optional<ScreenFrame> latestFrame() const = 0;
    virtual void requestFreshFrame(std::function<void(Result<ScreenFrame>)> done) = 0;
    virtual QString backendName() const = 0;

signals:
    void frameReady(const nexa::ScreenFrame &frame);
    void failed(const nexa::Error &error);
    void runningChanged(bool running);
};

} // namespace nexa
```

### 3.3 `system/input/IInputBackend.h` Extension (Integrator)
Add virtual `mouseDrag` with a default implementation using `mouseMoveAbs` / `mouseClick` fallback (overridden natively by `WinInputBackend`, `HelperInputBackend`, `PortalInputBackend`, `CombinedInputBackend`, `XTestInputBackend`):
```cpp
virtual void mouseDrag(int fromX, int fromY, int toX, int toY, int screenWidth, int screenHeight,
                       int button, Done done);
```

### 3.4 `system/input/MouseTakeoverGuard.h` (Phase 1)
```cpp
namespace nexa {
class MouseTakeoverGuard : public QObject {
    Q_OBJECT
public:
    explicit MouseTakeoverGuard(QObject *parent = nullptr);
    void setEnabled(bool enabled);
    void setThresholdPx(int px);
    void setHardcoreLocked(bool locked);
    void startWatching();
    void stopWatching();
    bool isWatching() const;
    // Called right before/after Nexa moves the pointer synthetically so self-moves are ignored.
    void noteSyntheticMove(QPoint screenPos, qint64 nowMs = 0);
    // Pure filter usable in unit tests without OS cursor polling.
    bool evaluateSample(QPoint physicalPos, qint64 nowMs);

signals:
    void userTookOver(QPoint position, double distancePx);
};
} // namespace nexa
```

### 3.5 `core/live/LiveSafety.h` (Phase 1)
```cpp
namespace nexa {
struct LiveSafetyAssessment {
    bool allowedWithoutPrompt{false};
    bool sensitive{false};
    QString reason;
};

class LiveSafety {
public:
    // Pure classifier for Smart Live Safeguards mode.
    static LiveSafetyAssessment classify(const ToolSpec &spec, const QJsonObject &arguments);
    static bool isGuiNavigationTool(const QString &toolName);
    static bool looksSensitiveTextOrAction(const QString &toolName, const QJsonObject &arguments, QString *reasonOut = nullptr);
};
} // namespace nexa
```

### 3.6 `core/live/SteeringQueue.h` (Phase 1)
```cpp
namespace nexa {
struct SteeringNote {
    QString text;
    QString source;      // live-voice | live-text
    qint64 timestampMs{0};
};

class SteeringQueue {
public:
    void push(QString text, QString source, qint64 timestampMs = 0);
    bool isEmpty() const;
    int size() const;
    QList<SteeringNote> drain();
    void clear();
    // Formats drained notes into a single high-priority user steering message for Agent injection.
    static QString formatForAgent(const QList<SteeringNote> &notes);
};
} // namespace nexa
```

### 3.7 `system/a11y/FastActionTools.h` (Phase 1)
```cpp
namespace nexa {
class IScreenStream;
class IScreenReader;
class IInputBackend;
class MouseTakeoverGuard;
class ToolRegistry;

struct ActionStep {
    QString op; // move | click | double_click | right_click | drag | hover | type | key | scroll | wait | wait_stable
    int x{0}, y{0}, toX{0}, toY{0};
    int dx{0}, dy{0};
    QString text;
    QString keys;
    int ms{0};
    int button{1};
};

Result<QList<ActionStep>> parseActionBatch(const QJsonObject &arguments);

struct FastActionDeps {
    std::function<IInputBackend *()> input;
    IScreenStream *screenStream{nullptr};
    IScreenReader *screenReader{nullptr};
    MouseTakeoverGuard *takeoverGuard{nullptr};
    std::function<bool()> allowed;
    std::function<void(QPoint screenPos, const QString &kind)> onVisualFeedback; // click ripple / drag trail
};

void registerFastActionTools(ToolRegistry &registry, FastActionDeps deps);
// Registers: `screen_act` (batched fast GUI actions with optional post-action frame + a11y outline).
} // namespace nexa
```

### 3.8 `ui/OverlayScene.h` & `ui/OverlayPainter.h` (Phase 2)
Pure Qt Widgets/Gui module (`nexa_ui`, NO `core/` dependency):
```cpp
namespace nexa {

enum class OverlayKind { Box, Circle, Arrow, Callout, Path, ClickRipple, DragTrail };

struct OverlayItem {
    QString id;
    OverlayKind kind{OverlayKind::Box};
    QRectF rect;                    // normalized 0..1 OR pixel coords depending on `normalized`
    QPointF from;                   // Arrow / DragTrail start
    QPointF to;                     // Arrow / DragTrail end / ClickRipple center
    QList<QPointF> points;          // Path / Sketch polyline
    QString label;                  // Callout / Box badge text
    QColor color;                   // invalid = use theme accent
    bool normalized{false};         // false = screen pixels in referenceSize; true = 0..1
    QSizeF referenceSize;           // screen/image size the pixel coords belong to
    qint64 createdMs{0};
    int ttlMs{6000};                // 0 = persistent until cleared
};

class OverlayScene {
public:
    void upsert(OverlayItem item);
    bool remove(const QString &id);
    void clearAnnotations();        // clears Box/Circle/Arrow/Callout/Path (keeps watchBorder)
    void clearAll();
    void addClickRipple(QPointF pos, QSizeF refSize, qint64 nowMs, const QColor &color = {});
    void addDragTrail(QPointF from, QPointF to, QSizeF refSize, qint64 nowMs, const QColor &color = {});
    void setWatchBorder(bool active, const QString &badgeText = {});
    bool watchBorderActive() const;
    QString watchBorderBadge() const;
    // Removes expired items; returns true if anything still active/animating.
    bool pruneExpired(qint64 nowMs);
    const QList<OverlayItem> &items() const;
    bool hasActiveVisuals() const;
    static QPointF mapPoint(QPointF pt, bool normalized, QSizeF refSize, QSizeF canvasSize);
    static QRectF mapRect(const QRectF &r, bool normalized, QSizeF refSize, QSizeF canvasSize);
};

class OverlayPainter {
public:
    static void paint(QPainter &painter, const QSizeF &canvasSize, const OverlayScene &scene,
                      const ThemeTokens &tokens, qint64 nowMs);
};
} // namespace nexa
```

### 3.9 `system/a11y/OverlayTools.h` (Phase 2)
Pure sink interface in `system/` (NO `ui/` include!):
```cpp
namespace nexa {
struct OverlayAnnotationRequest {
    QString id;
    QString kind;                   // box | circle | arrow | callout | path
    double x{0}, y{0}, w{0}, h{0};
    double toX{0}, toY{0};
    QList<QPointF> points;
    QString label;
    QString colorHex;
    bool normalized{false};
    QSize referenceSize;
    int ttlMs{8000};
};

class IOverlaySink {
public:
    virtual ~IOverlaySink() = default;
    virtual void addAnnotation(const OverlayAnnotationRequest &req) = 0;
    virtual void clearAnnotations() = 0;
    virtual void showClickRipple(QPoint screenPos, QSize refSize) = 0;
    virtual void showDragTrail(QPoint from, QPoint to, QSize refSize) = 0;
    virtual QSize overlayScreenSize() const = 0;
};

struct LastGuidedTarget {
    QPoint center;
    QSize referenceSize;
    QString label;
    QString kind;
};

void registerOverlayTools(ToolRegistry &registry, IOverlaySink *sink,
                          std::function<bool()> allowed,
                          std::function<void(const LastGuidedTarget &)> onGuidedTarget = {});
// Registers: `overlay_annotate`, `overlay_clear`.
} // namespace nexa
```

### 3.10 `core/ai/ILiveSession.h` (Phase 4)
```cpp
namespace nexa {

enum class LiveSessionStatus { Disconnected, Connecting, Ready, Closing, Error };

struct LiveSessionConfig {
    QString apiKey;                 // NEVER logged or exposed in error strings
    QString endpointUrl;            // optional override (for tests/proxies)
    QString model;                  // e.g. gemini-2.5-flash-native-audio-preview-12-2025
    QString voiceName;              // e.g. Aoede
    QString systemInstruction;
    QList<ToolSpec> tools;
    bool requestAudioOutput{true};  // false when using Nexa's own ZipVoice/Piper TTS
};

struct LiveToolCall {
    QString id;
    QString name;
    QJsonObject arguments;
};

class ILiveSession : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    virtual void connectSession(const LiveSessionConfig &config) = 0;
    virtual void disconnectSession() = 0;
    virtual LiveSessionStatus status() const = 0;
    virtual QString providerName() const = 0;

    virtual void sendAudioPcm16k(const QByteArray &pcm16kMono) = 0;
    virtual void sendVideoFrameJpeg(const QByteArray &jpegBytes) = 0;
    virtual void sendUserText(const QString &text, bool endOfTurn = true) = 0;
    virtual void sendToolResponse(const QString &callId, const QString &toolName,
                                  const QString &resultText, bool ok = true,
                                  const std::optional<ImageAttachment> &image = std::nullopt) = 0;
    virtual void interrupt() = 0;

signals:
    void statusChanged(nexa::LiveSessionStatus status);
    void connected();
    void disconnected();
    void audioDeltaPcm24k(const QByteArray &pcm24kMono);
    void outputTranscriptDelta(const QString &text);
    void inputTranscriptReceived(const QString &text);
    void toolCallRequested(const nexa::LiveToolCall &call);
    void toolCallCancelled(const QStringList &callIds);
    void turnComplete();
    void interrupted();
    void failed(const nexa::Error &error);
};

} // namespace nexa
```

### 3.11 `core/live/LiveSessionState.h` (Phase 3)
```cpp
namespace nexa {
enum class LiveModeKind { Act, Guide };
enum class LiveEngineKind { GeminiLive, Universal };
enum class LiveInputMode { Voice, Text };
enum class LivePhase {
    Off, Starting, Watching, Listening, Thinking, Acting, Guiding,
    AwaitingApproval, PausedByUser, Stopping
};

class LiveSessionState {
public:
    LivePhase phase() const;
    LiveModeKind mode() const;
    LiveEngineKind engine() const;
    LiveInputMode inputMode() const;
    bool isActive() const;
    bool screenWatchActive() const;
    bool micActive() const;
    bool inputToolsAllowed() const; // false in Guide mode or Off/Paused

    void enter(LiveModeKind mode, LiveEngineKind engine);
    void exit();
    void setPhase(LivePhase phase);
    void setMode(LiveModeKind mode);
    void setEngine(LiveEngineKind engine);
    void setInputMode(LiveInputMode input);
    void setMicMuted(bool muted);
    bool isMicMuted() const;
    void pauseByUser(const QString &reason);
    void resumeFromPause();
    QString pauseReason() const;

    // Returns true when Esc is pressed twice within `windowMs` (default 1000 ms).
    bool recordEscapePress(qint64 nowMs, qint64 windowMs = 1000);
    static QString phaseLabel(LivePhase phase);
};
} // namespace nexa
```

---

## 4. Parallel File Ownership Matrix (Zero Collisions)

| Agent | Exclusive Owned Files (Write Boundary) |
|---|---|
| **Agent 1 (Phase 1)** | `system/screen/IScreenStream.h`, `ScreenStream.h/.cc`, `FrameDiff.h/.cc`; `system/input/MouseTakeoverGuard.h/.cc`; `system/a11y/FastActionTools.h/.cc`; `core/live/LiveSafety.h/.cc`, `SteeringQueue.h/.cc`; `tests/ScreenStreamDiffTest.cc`, `FastActionBatchTest.cc`, `MouseTakeoverGuardTest.cc`, `LiveSafetyTest.cc`, `SteeringQueueTest.cc` |
| **Agent 2 (Phase 2)** | `ui/OverlayScene.h/.cc`, `ui/OverlayPainter.h/.cc`; `app/LiveOverlayWindow.h/.cc`; `system/a11y/OverlayTools.h/.cc`; `tests/OverlaySceneTest.cc`, `tests/OverlayToolsTest.cc` |
| **Agent 3 (Phase 3)** | `core/live/LiveSessionState.h/.cc`; `app/LiveHudBar.h/.cc`; `app/LiveSettingsPage.h/.cc`; `app/LiveModeController.h/.cc`; `tests/LiveSessionStateTest.cc`, `tests/LiveHudBarTest.cc` |
| **Agent 4 (Phase 4)** | `core/ai/ILiveSession.h`; `core/ai/GeminiLiveProtocol.h/.cc`; `core/ai/GeminiLiveSession.h/.cc`; `voice/tts/LiveAudioPlayer.h/.cc`; `tests/GeminiLiveProtocolTest.cc`, `tests/GeminiLiveSessionTest.cc` |
| **Agent 5 (Phase 5)** | `tests/LiveModeIntegrationTest.cc`, `tests/LivePolicyMatrixTest.cc`; `docs/superpowers/plans/2026-12-18-live-mode.md`; plus end-to-end build/ASan/screenshot QA once Integrator finishes wiring |
| **Agent 6 (Integrator)** | ALL shared/existing files: `*/CMakeLists.txt`, `core/config/Config.*`, `core/policy/PolicyEngine.*`, `core/agent/Agent.*`, `core/mission/MissionControl.*`, `core/intent/PcIntents.*`, `system/input/IInputBackend.h` + existing input backends, `system/SystemTools.cc`, `app/AppController.*`, `app/MainWindow.*`, `app/SettingsDialog.*`, `app/main.cc`, `ARCHITECTURE.md`, `CLAUDE.md`, `packaging/linux-freeze.manifest` |
