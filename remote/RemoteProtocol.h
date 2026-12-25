#pragma once

#include "remote/RemoteRoutes.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QString>
#include <QStringList>

#include <optional>

namespace nexa::remote {

// The web remote's wire format (pure). JSON text frames in both directions, every message
// {"t": type, …}; a spoken request travels as a binary frame instead — one frame is one whole
// utterance of 16 kHz mono 16-bit PCM — so there is no base64 and no message type for it.

inline constexpr int kVersion = 1;
// A request of a few thousand characters, not a file.
inline constexpr qsizetype kMaxTextFrame = 16 * 1024;
// One minute of 16 kHz mono 16-bit audio.
inline constexpr qsizetype kMaxAudioFrame = 60 * 16'000 * 2;

// Theme tokens + design layout knobs mirrored from the PC window onto both the web remote
// and the native Nexa Phone app. Serialised as hex colour strings + enum names.
struct ThemeStyle {
    QString themeId;
    QString designId;
    QString ground;
    QString panel;
    QString panelRaised;
    QString line;
    QString text;
    QString muted;
    QString idle;
    QString wake;
    QString listen;
    QString stt;
    QString think;
    QString act;
    QString speak;
    QString fast;
    QString error;
    QString onAccent;
    QString fontFace;       // "sans" | "mono" | "serif"
    QString bubbleStyle;    // "bubbles" | "lines" | "cards"
    int radius{10};

    bool isEmpty() const { return ground.isEmpty() && text.isEmpty(); }
    bool operator==(const ThemeStyle &) const = default;
};

// Synchronized Nexa Live state mirrored between the PC's LiveModeController and paired Android /
// remote clients so every control, safeguard prompt, and status ticker stays identical across devices.
struct LiveState {
    bool active{false};
    QString phase;              // "off"|"starting"|"watching"|"listening"|"thinking"|"acting"|"guiding"|"approval"|"paused"|"stopping"
    QString mode;               // "act" | "guide"
    QString engine;             // "gemini-live" | "openai-realtime" | "universal"
    QString engineLabel;        // e.g. "Gemini Live", "OpenAI Realtime", or active PC provider name
    QString inputMode;          // "voice" | "text"
    bool micMuted{false};
    bool screenBlinded{false};
    QString ticker;
    bool paused{false};
    QString pauseReason;
    bool guidedAvailable{false};
    QString guidedLabel;
    bool geminiAvailable{false};
    bool openAiRealtimeAvailable{false};
    quint64 approvalId{0};
    QString approvalTool;
    QString approvalSummary;
    QString approvalRisk;

    bool operator==(const LiveState &) const = default;
};

// Cross-device continuity (Pillar 4): Chat Sessions, Mission Control tasks, and Proactive timers/watchers/alerts.
struct RemoteSessionTurn {
    QString role;           // "user" | "assistant" | "notice" | "error"
    QString text;
    QString source;         // "gui" | "voice" | "phone" | "phone-voice" | "proactive"
    QString attachments;
    QStringList steps;

    bool operator==(const RemoteSessionTurn &) const = default;
};

struct RemoteSessionSummary {
    QString id;
    QString title;
    QString preview;
    bool pinned{false};
    int turnCount{0};
    qint64 updatedMs{0};

    bool operator==(const RemoteSessionSummary &) const = default;
};

struct SessionsSnapshot {
    QString activeSessionId;
    QString activeTitle;
    bool includeTurns{true};
    QList<RemoteSessionSummary> sessions;
    QList<RemoteSessionTurn> activeTurns;

    bool operator==(const SessionsSnapshot &) const = default;
};

struct RemoteTaskItem {
    quint64 id{0};
    quint64 parentId{0};
    QString agentId;
    QString role;
    QString title;
    QString state;          // "QUEUED" | "RUNNING" | "AWAITING YOU" | "DELEGATING" | "PAUSED" | "DONE" | "FAILED" | "STOPPED"
    QString subStatus;
    int progress{0};
    int steps{0};
    int toolCalls{0};
    QStringList checklist;
    QString lastError;

    bool operator==(const RemoteTaskItem &) const = default;
};

struct MissionSnapshot {
    int running{0};
    int queued{0};
    int awaiting{0};
    int slotsTotal{0};
    int doneToday{0};
    QList<RemoteTaskItem> tasks;

    bool operator==(const MissionSnapshot &) const = default;
};

struct RemoteProactiveItem {
    QString id;
    QString kind;           // "timer" | "reminder" | "routine" | "watcher"
    QString label;
    QString action;         // "notify" | "prompt" | "skill"
    QString detail;
    bool enabled{true};
    qint64 dueAtMs{0};
    int durationSec{0};

    bool operator==(const RemoteProactiveItem &) const = default;
};

struct RemoteProactiveAlert {
    QString itemId;
    QString kind;           // "timer" | "reminder" | "routine" | "watcher"
    QString title;
    QString message;
    QString action;         // "notify" | "prompt" | "skill"
    bool missedCatchUp{false};
    qint64 triggeredAtMs{0};

    bool operator==(const RemoteProactiveAlert &) const = default;
};

// What a client may send.
struct ClientMessage {
    enum class Type {
        Hello, Text, Cancel, Ping, Unlock, Answer, LiveAction, SessionAction, MissionAction, ProactiveAction,
    };
    Type type{Type::Ping};
    QString token;      // Hello: the token pairing handed out
    QString text;       // Text: the request, as typed
    QString action;     // LiveAction / SessionAction / MissionAction / ProactiveAction verb
    QString target;     // SessionAction / ProactiveAction: session id/query or proactive item id/label
    QString arg;        // Optional text / title / duration / task prompt argument
    quint64 id{0};      // Answer / LiveAction(answer) / MissionAction(task id)
    bool allow{false};  // Answer / LiveAction(answer|mic_mute) / SessionAction(pin) / ProactiveAction(toggle)
};

// Anything malformed, unknown or oversized is refused rather than guessed at.
std::optional<ClientMessage> decode(QByteArrayView frame);

// What the server sends. `mode` is the Nexa core's state as NexaCoreSpec names it on the wire
// ("idle", "listen", "act", …) and `nodes` the satellites an action lights ("pc", "tools", …),
// so the phone can draw the same core as the PC.
// `routes`: every way a phone can reach this PC (it keeps them, for when it is away); `fingerprint`: Nexa's own
// certificate, which the direct routes (the Wi-Fi, Tailscale) must show.
QByteArray welcome(const QString &device, bool voice, bool busy, const QString &mode = {},
                   const QList<RemoteRoute> &routes = {}, const QString &fingerprint = {},
                   const std::optional<ThemeStyle> &theme = std::nullopt);
QByteArray theme(const ThemeStyle &style);                          // live theme/design change on the PC
QByteArray routes(const QList<RemoteRoute> &routes);                // the ways changed (a tunnel came up, …)
QByteArray state(const QString &mode, const QStringList &nodes = {});
QByteArray accepted(const QString &text, const QString &source, const QString &attachments = {});    // a request, from this phone or elsewhere
QByteArray delta(const QString &text);                              // more of the reply
QByteArray step(const QString &description, bool ok);               // a tool ran
QByteArray finished(const QString &reason);                         // "stop", "cancelled", "error", …
QByteArray failed(const QString &message);
QByteArray transcript(const QString &text);                         // what the phone's recording said
QByteArray speech(const QString &url);                              // the reply read aloud, as a WAV to fetch
QByteArray busy(bool busy);
// `code` lets the page act without reading prose: "unauthorized", "busy", "invalid", "too-fast", "no-voice".
QByteArray error(const QString &code, const QString &message);
QByteArray pong();
// Hardcore mode: whether the PC's keyboard and mouse are locked, and the sentence that says until when.
QByteArray lock(bool locked, const QString &text);
// A question a task waits on (the confirm-risky policy's), answered with answer(id, allow); settled when it was.
QByteArray approval(quint64 id, const QString &agent, const QString &tool, const QString &question);
QByteArray settled(quint64 id, bool allowed);
// Nexa Live state, throttled screen-frame notification, and visual overlay scene JSON.
QByteArray liveState(const LiveState &state);
QByteArray liveFrame(quint64 seq, int width, int height, int realWidth, int realHeight);
QByteArray liveOverlay(const QString &sceneJson);
// Cross-device continuity snapshots and proactive alert notifications.
QByteArray sessionsState(const SessionsSnapshot &snapshot);
QByteArray missionState(const MissionSnapshot &snapshot);
QByteArray proactiveState(const QList<RemoteProactiveItem> &items);
QByteArray proactiveAlert(const RemoteProactiveAlert &alert);

// The same messages as Nexa's own phone app reads them (the browser page reads the JSON itself).
struct ServerMessage {
    enum class Type {
        Welcome, Accepted, Delta, Step, Finished, Failed, Transcript, Speech, Busy, Error, Pong, State, Lock, Approval,
        Settled, Routes, Theme, LiveState, LiveFrame, LiveOverlay, SessionsState, MissionState, ProactiveState,
        ProactiveAlert,
    };
    Type type{Type::Pong};
    QString text;       // Accepted, Delta, Step, Failed, Transcript, Error: the words; Lock: until when; Approval: the question
    QString source;     // Accepted: "pc", "phone" or "phone-voice"
    QString attachments; // Accepted: human summary of attached files ("a.txt (120 B)")
    QString device;     // Welcome: this phone, as it was named when it paired
    QString reason;     // Finished
    QString url;        // Speech: the WAV, relative to the server
    QString code;       // Error
    QString mode;       // Welcome, State: the core's state ("idle", "listen", …; empty from an older PC)
    QStringList nodes;  // State: the satellites lit ("voice", "pc", "tools", "phone")
    int version{0};     // Welcome
    bool ok{true};      // Step
    bool busy{false};   // Welcome, Busy
    bool voice{false};  // Welcome: the PC can hear a recording
    bool locked{false}; // Lock: hardcore mode holds the PC's keyboard and mouse
    quint64 id{0};      // Approval, Settled: the question
    QString agent;      // Approval: who asks ("CODE-02")
    QString tool;       // Approval: what for
    bool allow{false};  // Settled: how it was answered
    QList<RemoteRoute> routes;  // Welcome, Routes: the ways to this PC
    QString fingerprint;        // Welcome: Nexa's own certificate
    std::optional<ThemeStyle> theme; // Welcome, Theme: PC colour palette & design tokens
    std::optional<LiveState> live;   // LiveState: mirrored PC Nexa Live session state
    quint64 seq{0};                  // LiveFrame: monotonic screen frame sequence
    int width{0};                    // LiveFrame: encoded JPEG width
    int height{0};                   // LiveFrame: encoded JPEG height
    int realWidth{0};                // LiveFrame: screen width
    int realHeight{0};               // LiveFrame: screen height
    QString overlayJson;             // LiveOverlay: OverlayScene::toJsonString payload
    std::optional<SessionsSnapshot> sessions;             // SessionsState
    std::optional<MissionSnapshot> mission;               // MissionState
    QList<RemoteProactiveItem> proactiveItems;            // ProactiveState
    std::optional<RemoteProactiveAlert> proactiveAlert;   // ProactiveAlert
};

// Unknown types are refused; missing fields take their empty value.
std::optional<ServerMessage> decodeServer(QByteArrayView frame);

// What a client sends.
QByteArray hello(const QString &token);
QByteArray text(const QString &request);
QByteArray cancel();
QByteArray ping();
QByteArray unlock();                            // Unlock PC
QByteArray answer(quint64 id, bool allow);      // Approve / Deny
QByteArray liveAction(const QString &action, const QString &arg = {}, quint64 id = 0, bool allow = false);
QByteArray sessionAction(const QString &action, const QString &target = {}, const QString &arg = {}, bool allow = false);
QByteArray missionAction(const QString &action, quint64 id = 0, const QString &arg = {});
QByteArray proactiveAction(const QString &action, const QString &target = {}, const QString &arg = {}, bool allow = false);

} // namespace nexa::remote
