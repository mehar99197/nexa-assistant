#pragma once

#include "core/live/LiveSessionState.h"
#include "ui/NexaThemes.h"

#include <QPoint>
#include <QString>
#include <QWidget>

#include <optional>

class QFrame;
class QLabel;
class QLineEdit;
class QPushButton;
class QScreen;
class QToolButton;

namespace nexa {

class NexaCoreWidget;

namespace detail {
class LiveWaveformWidget;
} // namespace detail

// Floating always-on-top, frameless, draggable HUD bar for Nexa Live (View in MVC / Mediator
// participant). Anchors top-center on the active screen, wears the active Nexa ThemePack
// (ThemeTokens + ThemeChrome), and reveals contextual sub-strips (live ticker, inline approval,
// mouse-takeover pause) only when needed so the bar stays compact and non-focus-stealing.
class LiveHudBar : public QWidget {
    Q_OBJECT
public:
    explicit LiveHudBar(QWidget *parent = nullptr);
    ~LiveHudBar() override;

    void applyTheme(const ThemePack &pack);
    const ThemePack &theme() const { return pack_; }

    void setPhase(LivePhase phase);
    LivePhase phase() const { return phase_; }
    void setMode(LiveModeKind mode);
    LiveModeKind mode() const { return mode_; }
    void setEngine(LiveEngineKind engine, const QString &providerLabel = {});
    LiveEngineKind engine() const { return engine_; }
    void setInputMode(LiveInputMode inputMode);
    LiveInputMode inputMode() const { return inputMode_; }
    void setMicMuted(bool muted);
    bool isMicMuted() const { return micMuted_; }
    void setScreenBlinded(bool blinded);
    bool isScreenBlinded() const { return screenBlinded_; }
    void setAudioLevel(double level);
    double audioLevel() const { return audioLevel_; }
    void setLatencyMetrics(const QString &badgeText, const QString &tooltip = {});
    QString latencyBadgeText() const;

    // Live single-line elided transcript or action ticker (empty hides the strip).
    void setTranscriptTicker(const QString &text);
    QString transcriptTicker() const { return tickerFullText_; }

    // Compact non-focus-stealing inline approval row for Smart Live Safeguards.
    void showApproval(quint64 actionId, const QString &tool, const QString &summary, const QString &risk);
    void clearApproval();
    bool hasPendingApproval() const { return pendingApprovalId_.has_value(); }
    std::optional<quint64> pendingApprovalId() const { return pendingApprovalId_; }

    // Compact takeover paused row with Resume / Stop actions.
    void showPaused(const QString &reason);
    void clearPaused();
    bool isPausedVisible() const;

    // Optional one-click "Do it for me" affordance when Guide mode highlighted a target.
    void setGuidedTargetAvailable(bool available, const QString &label = {});

    void anchorToTopCenter(QScreen *screen = nullptr);
    void focusTextInput();
    void setCoreAnimated(bool animated);

signals:
    void modeToggled(nexa::LiveModeKind mode);
    void engineToggleRequested();
    void inputModeToggled(nexa::LiveInputMode inputMode);
    void textSubmitted(const QString &text);
    void approvalDecided(quint64 actionId, bool approved);
    void resumeRequested();
    void stopRequested();
    void expandRequested();
    void escapePressed();
    void doItForMeRequested();
    void screenBlindedToggled(bool blinded);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    void buildUi();
    void pinOnCompositor();
    void applyVisualState();
    void refreshTickerElision();
    void refreshLayoutGeometry();
    void clampToScreen();
    void toggleInputMode();
    void submitTextField();
    QColor phaseAccent() const;

    ThemePack pack_;
    LivePhase phase_{LivePhase::Watching};
    LiveModeKind mode_{LiveModeKind::Act};
    LiveEngineKind engine_{LiveEngineKind::Universal};
    QString providerLabel_;
    LiveInputMode inputMode_{LiveInputMode::Voice};
    bool micMuted_{false};
    bool screenBlinded_{false};
    double audioLevel_{0.0};

    QString tickerFullText_;
    std::optional<quint64> pendingApprovalId_;
    bool dragging_{false};
    bool userMoved_{false};
    QPoint dragOffset_;

    // Main row widgets.
    NexaCoreWidget *core_{nullptr};
    QLabel *phaseLabel_{nullptr};
    QLabel *latencyBadge_{nullptr};
    detail::LiveWaveformWidget *waveform_{nullptr};
    QFrame *modePill_{nullptr};
    QPushButton *actButton_{nullptr};
    QPushButton *guideButton_{nullptr};
    QPushButton *engineButton_{nullptr};
    QToolButton *inputModeButton_{nullptr};
    QLineEdit *textInput_{nullptr};
    QPushButton *doItButton_{nullptr};
    QToolButton *privacyButton_{nullptr};
    QPushButton *stopButton_{nullptr};
    QToolButton *expandButton_{nullptr};

    // Contextual sub-strips (hidden until active).
    QFrame *tickerStrip_{nullptr};
    QLabel *tickerLabel_{nullptr};

    QFrame *approvalStrip_{nullptr};
    QLabel *approvalTitle_{nullptr};
    QLabel *approvalDetail_{nullptr};
    QLabel *approvalHint_{nullptr};
    QPushButton *approveButton_{nullptr};
    QPushButton *denyButton_{nullptr};

    QFrame *pausedStrip_{nullptr};
    QLabel *pausedLabel_{nullptr};
    QPushButton *resumeButton_{nullptr};
    QPushButton *pausedStopButton_{nullptr};
};

} // namespace nexa
