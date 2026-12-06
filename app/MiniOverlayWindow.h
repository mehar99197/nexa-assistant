#pragma once

#include "ui/NexaCoreSpec.h"
#include "ui/NexaCorePainter.h"

#include <QColor>
#include <QPoint>
#include <QTimer>
#include <QWidget>

class QFrame;
class QLabel;
class QPushButton;

namespace nexa {

class NexaCoreWidget;
class WaveformWidget;

// Floating frameless top-center pill + quick-response dropdown card + collapsible corner orb
// for Nexa Mission Control on Windows 10/11.
class MiniOverlayWindow : public QWidget {
    Q_OBJECT
public:
    explicit MiniOverlayWindow(QWidget *parent = nullptr);

    void setCoreMode(CoreMode mode);
    void setAvatarLook(AvatarLook look);
    void setAvatarShape(AvatarShape shape);
    void setCustomAvatarPath(const QString &path);
    void setLevel(double level);
    void setAccent(const QColor &primary, const QColor &secondary);
    void setHotkeyBadge(const QString &badge);
    void setHandsFree(bool enabled);
    void setStatusLine(const QString &text);
    void showQuickReply(const QString &title, const QString &body);
    void clearQuickReply();
    void setCallActive(bool active, const QString &label = {});
    void setOrbCollapsed(bool collapsed);
    bool isOrbCollapsed() const { return orbCollapsed_; }
    void repositionDefault();

signals:
    void talkPressed();
    void talkReleased();
    void handsFreeToggled(bool enabled);
    void callPhoneClicked();
    void expandRequested();

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

private:
    void applyGeometryForState();

    QFrame *pillFrame_{nullptr};
    QFrame *orbFrame_{nullptr};
    QFrame *replyCard_{nullptr};

    NexaCoreWidget *pillCore_{nullptr};
    NexaCoreWidget *orbCore_{nullptr};
    WaveformWidget *waveform_{nullptr};

    QLabel *statusLabel_{nullptr};
    QLabel *hotkeyLabel_{nullptr};
    QLabel *callBadge_{nullptr};
    QPushButton *handsFreeBtn_{nullptr};
    QPushButton *callBtn_{nullptr};
    QPushButton *expandBtn_{nullptr};
    QPushButton *collapseBtn_{nullptr};

    QLabel *replyTitle_{nullptr};
    QLabel *replyBody_{nullptr};
    QPushButton *dismissReplyBtn_{nullptr};

    QTimer replyAutoHide_;
    bool orbCollapsed_{false};
    bool callActive_{false};
    bool dragging_{false};
    QPoint dragOffset_;
    QPoint pressGlobal_;
};

} // namespace nexa
