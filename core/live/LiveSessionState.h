#pragma once

#include <QString>
#include <QtGlobal>

#include <optional>

namespace nexa {

enum class LiveModeKind { Act, Guide };
enum class LiveEngineKind { GeminiLive, OpenAiRealtime, Universal };
enum class LiveInputMode { Voice, Text };
enum class LivePhase {
    Off,
    Starting,
    Watching,
    Listening,
    Thinking,
    Acting,
    Guiding,
    AwaitingApproval,
    PausedByUser,
    Stopping,
};

// Pure state machine (State pattern) for a Nexa Live session. Tracks lifecycle phase, Act vs Guide
// authorization, active dual-engine selection, Voice vs Text input mode, pause state, and Esc×2
// double-press cancellation without any QtWidgets dependency.
class LiveSessionState {
public:
    LivePhase phase() const { return phase_; }
    LiveModeKind mode() const { return mode_; }
    LiveEngineKind engine() const { return engine_; }
    LiveInputMode inputMode() const { return inputMode_; }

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
    bool isMicMuted() const { return micMuted_; }
    void setScreenBlinded(bool blinded);
    bool isScreenBlinded() const { return screenBlinded_; }
    void pauseByUser(const QString &reason);
    void resumeFromPause();
    QString pauseReason() const { return pauseReason_; }

    // Returns true when Esc is pressed twice within `windowMs` (default 1000 ms).
    bool recordEscapePress(qint64 nowMs, qint64 windowMs = 1000);
    static QString phaseLabel(LivePhase phase);

private:
    LivePhase phase_{LivePhase::Off};
    LiveModeKind mode_{LiveModeKind::Act};
    LiveEngineKind engine_{LiveEngineKind::Universal};
    LiveInputMode inputMode_{LiveInputMode::Voice};
    bool micMuted_{false};
    bool screenBlinded_{false};
    QString pauseReason_;
    std::optional<qint64> lastEscapeMs_;
};

} // namespace nexa
