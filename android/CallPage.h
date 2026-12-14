#pragma once

#include "ui/NexaCorePainter.h"
#include "ui/NexaCoreSpec.h"
#include "ui/NexaTheme.h"

#include <QElapsedTimer>
#include <QHash>
#include <QPixmap>
#include <QString>
#include <QTimer>
#include <QWidget>

class QLabel;
class QListWidget;
class QListWidgetItem;
class QPlainTextEdit;
class QPushButton;

namespace nexa {

class NexaCoreWidget;

// Full-screen voice call UI for Nexa Phone (360px-safe): handles Incoming calls (Answer / Decline),
// Active live voice calls (route indicator, MM:SS timer, interactive 3D avatar core, live captions,
// side-by-side background tasks tray, Mute / Speak / Summary / End, Pocket lock overlay), and the
// Post-Call Summary card (Copy / Back to Chat).
class CallPage : public QWidget {
    Q_OBJECT
public:
    enum class Phase { Incoming, Active, Summary };

    explicit CallPage(QWidget *parent = nullptr);

    void setTokens(const ThemeTokens &tokens);
    void showIncoming(const QString &persona, const QString &reason);
    void showActive(const QString &persona, const QString &via = {});
    void showSummary(const QString &summary, int durationSec = 0);
    void setRouteLabel(const QString &via);
    void setCallState(const QString &stateText, CoreMode mode);
    void setRecording(bool recording);
    void setCaption(const QString &speaker, const QString &text);
    void upsertTask(quint64 taskId, const QString &title, const QString &status, const QString &detail = {});
    void setLevel(double level);
    void setAvatarLook(AvatarLook look);
    void setAvatarShape(AvatarShape shape);
    void setCustomAvatarPixmap(const QPixmap &pixmap);
    void setMuted(bool muted);
    bool isMuted() const { return muted_; }
    Phase phase() const { return phase_; }

signals:
    void answerClicked();
    void declineClicked();
    void endClicked();
    void muteToggled(bool muted);
    void speakClicked();
    void summarizeClicked();
    void summaryDoneClicked();

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    void updateTimerText();
    void setPocketMode(bool on);
    QRect waveStripRect() const;
    void rebuildBackgroundCache();

    ThemeTokens tokens_;
    Phase phase_{Phase::Active};
    bool muted_{false};
    bool pocket_{false};
    bool recording_{false};
    double level_{0.0};
    QElapsedTimer callClock_;
    QElapsedTimer levelPaintClock_;
    QTimer tickTimer_;
    QPixmap bgCache_;

    QLabel *pcLink_{nullptr};
    QLabel *timerLabel_{nullptr};
    QPushButton *pocketBtn_{nullptr};
    QWidget *liveBody_{nullptr};
    NexaCoreWidget *core_{nullptr};
    QLabel *personaLabel_{nullptr};
    QLabel *stateLabel_{nullptr};
    QLabel *reasonLabel_{nullptr};
    QLabel *captionLabel_{nullptr};
    QWidget *tasksWrap_{nullptr};
    QLabel *tasksHeader_{nullptr};
    QListWidget *tasksList_{nullptr};
    QHash<quint64, QListWidgetItem *> taskItems_;
    QWidget *incomingBar_{nullptr};
    QWidget *activeBar_{nullptr};
    QPushButton *answerBtn_{nullptr};
    QPushButton *declineBtn_{nullptr};
    QPushButton *muteBtn_{nullptr};
    QPushButton *speakBtn_{nullptr};
    QPushButton *summaryBtn_{nullptr};
    QPushButton *endBtn_{nullptr};
    QWidget *summaryPanel_{nullptr};
    QLabel *summaryMeta_{nullptr};
    QPlainTextEdit *summaryText_{nullptr};
    QWidget *pocketOverlay_{nullptr};
};

} // namespace nexa
