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
    QString avatarLook;     // "core" | "female_light" | "naruto" | … | "custom"
    QString avatarShape;    // "full" | "orb" | "coin" | "bust" | "prism"
    QString avatarName;     // active desktop persona display name (e.g. "Nexa")
    QString avatarUrl;      // "/avatar/<id>.jpg" when custom desktop image/mesh preview is served

    bool isEmpty() const { return ground.isEmpty() && text.isEmpty(); }
    bool operator==(const ThemeStyle &) const = default;
};

// Live toggle states of PC controls mirrored between the desktop HUD and paired phones.
struct PcControls {
    bool screenShared{false};
    bool cameraShared{false};
    bool hardcoreSwitch{false};
    bool hardcoreLocked{false};
    bool hardcoreAvailable{false};

    bool operator==(const PcControls &) const = default;
};

// Account & Pro/Team Nexa AI status synced from the laptop to paired phones so a Pro user's
// phone automatically provisions Nexa AI without manually pasting API keys.
struct AccountSync {
    bool signedIn{false};
    bool proEntitled{false};
    QString plan;              // "free" | "pro" | "team"
    QString email;
    QString nexaAiBaseUrl;
    QString nexaAiToken;
    QString nexaAiModel;

    bool operator==(const AccountSync &) const = default;
};

// What a client may send.
struct ClientMessage {
    enum class Type {
        Hello, Text, Cancel, Ping, Unlock, Answer, SetControl,
        CallStart, CallAccept, CallDecline, CallEnd, CallAudioDone, CallMute,
        CallSummaryRequest, CallPstn, CallMode,
    };
    Type type{Type::Ping};
    QString token;      // Hello: the token pairing handed out
    QString text;       // Text: the request, as typed; CallPstn: optional reason
    QString control;    // SetControl: "screen" | "camera" | "hardcore"
    bool enabled{false}; // SetControl: desired on/off state
    QString callId;     // CallAccept, CallDecline, CallEnd, CallAudioDone, CallMute, CallSummaryRequest
    bool muted{false};  // CallMute
    bool parallelWork{true}; // CallMode: run spoken work tasks side-by-side during calls
    bool autoSummary{true};  // CallMode: automatically summarize call on hangup
    quint64 id{0};      // Answer: the question answered (approval's id)
    bool allow{false};  // Answer: yes or no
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
// Live desktop controls (Screen Share, Camera Share, Hardcore switch/lock) & Pro account sync.
QByteArray controls(const PcControls &controls);
QByteArray accountSync(const AccountSync &account);
// A question a task waits on (the confirm-risky policy's), answered with answer(id, allow); settled when it was.
QByteArray approval(quint64 id, const QString &agent, const QString &tool, const QString &question);
QByteArray settled(quint64 id, bool allowed);
// Bidirectional voice call signalling (PC <-> Phone).
QByteArray callIncoming(const QString &callId, const QString &caller, const QString &reason = {});
QByteArray callAccepted(const QString &callId);
QByteArray callEnded(const QString &callId, const QString &reason = {});
QByteArray callState(const QString &callId, const QString &state);
QByteArray callTranscript(const QString &callId, const QString &speaker, const QString &text);
QByteArray callTask(const QString &callId, quint64 taskId, const QString &title, const QString &status,
                    const QString &detail = {});
QByteArray callSummary(const QString &callId, int durationSec, const QString &summary, const QString &transcript = {});

// The same messages as Nexa's own phone app reads them (the browser page reads the JSON itself).
struct ServerMessage {
    enum class Type {
        Welcome, Accepted, Delta, Step, Finished, Failed, Transcript, Speech, Busy, Error, Pong, State, Lock, Approval,
        Settled, Routes, Theme, Controls, Account, CallIncoming, CallAccepted, CallEnded, CallState, CallTranscript,
        CallTask, CallSummary,
    };
    Type type{Type::Pong};
    QString text;       // Accepted, Delta, Step, Failed, Transcript, Error, CallTranscript, CallTask detail
    QString source;     // Accepted: "pc", "phone" or "phone-voice"; CallTranscript: "user" | "nexa" | "system"
    QString attachments; // Accepted: human summary of attached files ("a.txt (120 B)")
    QString device;     // Welcome: this phone, as it was named when it paired
    QString reason;     // Finished, CallIncoming, CallEnded
    QString callId;     // CallIncoming, CallAccepted, CallEnded, CallState, CallTranscript, CallTask, CallSummary
    QString caller;     // CallIncoming
    QString callState;  // CallState ("ringing" | "listening" | "thinking" | "speaking" | "working" | "ended")
    QString title;      // CallTask: short task title
    QString status;     // CallTask: "running" | "done" | "failed"
    QString summary;    // CallSummary: structured summary text
    QString transcript; // CallSummary: full timestamped transcript
    int durationSec{0}; // CallSummary: call length in seconds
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
    PcControls controls;        // Controls: live PC Screen/Camera/Hardcore toggle states
    AccountSync account;        // Account: signed-in PC plan + Pro Nexa AI auto-provisioning
};

// Unknown types are refused; missing fields take their empty value.
std::optional<ServerMessage> decodeServer(QByteArrayView frame);

// What a client sends.
QByteArray hello(const QString &token);
QByteArray text(const QString &request);
QByteArray cancel();
QByteArray ping();
QByteArray unlock();                            // Unlock PC
QByteArray setControl(const QString &control, bool enabled); // Toggle PC screen / camera / hardcore
QByteArray answer(quint64 id, bool allow);      // Approve / Deny
QByteArray callStart();
QByteArray callAccept(const QString &callId);
QByteArray callDecline(const QString &callId);
QByteArray callEnd(const QString &callId);
QByteArray callAudioDone(const QString &callId);
QByteArray callMute(const QString &callId, bool muted);
QByteArray callSummaryRequest(const QString &callId = {});
QByteArray callPstn(const QString &reason = {});
QByteArray callMode(bool parallelWork, bool autoSummary);

} // namespace nexa::remote
