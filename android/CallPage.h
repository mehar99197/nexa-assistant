#pragma once

#include "ui/NexaCorePainter.h"
#include "ui/NexaCoreSpec.h"
#include "ui/NexaTheme.h"

#include <QElapsedTimer>
#include <QString>
#include <QTimer>
#include <QWidget>

class QLabel;
class QPushButton;

namespace nexa {

class NexaCoreWidget;

// Full-screen voice call UI for Nexa Phone (Stonic Remote Call aesthetic): handles both Incoming
// calls (Assistant calling your Android phone: Answer / Decline + ringing state) and Active live
// voice calls (PC LINK header, MM:SS timer, glowing avatar/core dial, Mute, Camera photo, Pocket
// lock overlay, and red End button).
class CallPage : public QWidget {
    Q_OBJECT
public:
    enum class Phase { Incoming, Active };

    explicit CallPage(QWidget *parent = nullptr);

    void showIncoming(const QString &persona, const QString &reason);
    void showActive(const QString &persona);
    void setCallState(const QString &stateText, CoreMode mode);
    void setLevel(double level);
    void setAvatarLook(AvatarLook look);
    void setMuted(bool muted);
    bool isMuted() const { return muted_; }
    Phase phase() const { return phase_; }

signals:
    void answerClicked();
    void declineClicked();
    void endClicked();
    void muteToggled(bool muted);
    void cameraClicked();

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    void updateTimerText();
    void setPocketMode(bool on);

    Phase phase_{Phase::Active};
    bool muted_{false};
    bool pocket_{false};
    double level_{0.0};
    QElapsedTimer callClock_;
    QTimer tickTimer_;

    QLabel *pcLink_{nullptr};
    QLabel *timerLabel_{nullptr};
    NexaCoreWidget *core_{nullptr};
    QLabel *personaLabel_{nullptr};
    QLabel *stateLabel_{nullptr};
    QLabel *reasonLabel_{nullptr};
    QWidget *incomingBar_{nullptr};
    QWidget *activeBar_{nullptr};
    QPushButton *answerBtn_{nullptr};
    QPushButton *declineBtn_{nullptr};
    QPushButton *muteBtn_{nullptr};
    QPushButton *cameraBtn_{nullptr};
    QPushButton *pocketBtn_{nullptr};
    QPushButton *endBtn_{nullptr};
    QWidget *pocketOverlay_{nullptr};
};

} // namespace nexa
