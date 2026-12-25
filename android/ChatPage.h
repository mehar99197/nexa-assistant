#pragma once

#include "remote/RemoteProtocol.h"
#include "ui/NexaCoreSpec.h"
#include "ui/NexaTheme.h"

#include <QColor>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QWidget>

class QBoxLayout;
class QFrame;
class QHBoxLayout;
class QLabel;
class QPushButton;
class QStackedWidget;
class QVBoxLayout;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QToolButton;

namespace nexa {

class ElidedLabel;
class MessageDelegate;
class NexaCoreButton;
class NexaCoreWidget;

// The conversation, as the PC and every paired phone see it: the Nexa core with the state's name
// (large while the conversation is empty, a row at the top once it is not), the messages, a line
// to type in, and the core again as the Talk button. Text from Nexa is shown as text, never
// interpreted. It shows what it is told; PhoneWindow decides.
class ChatPage : public QWidget {
    Q_OBJECT
public:
    enum class Kind { User, FromPc, Nexa, Step, StepFailed, Heard, Error };
    enum class Status { Ok, Warn, Recording, Plain };

    explicit ChatPage(QWidget *parent = nullptr);

    void setScheme(ThemeScheme scheme);
    void applyRemoteTheme(const remote::ThemeStyle &style);
    void setStatus(const QString &text, Status status);
    // The core's state, the satellites lit, and the words under the state's name.
    void setCore(CoreMode mode, CoreNodes nodes, const QString &hint);
    void setLevel(double level);
    void addMessage(Kind kind, const QString &text, const QString &attachments = {});
    void addPendingFiles(const QStringList &paths);
    void clearPendingFiles();
    const QStringList &pendingFiles() const { return pendingFiles_; }
    void appendReply(const QString &text);      // more of the reply being written
    void endReply();
    void setBusy(bool busy);
    void setVoiceAvailable(bool available);
    void setRecording(bool recording);
    bool isHandsFree() const { return handsFree_; }
    void setHandsFree(bool enabled);
    void setLiveActive(bool active);
    bool isMoreOpen() const;
    bool isHubOpen() const;
    void openHub(int tab = 0);                  // 0 = Chats, 1 = Mission, 2 = Timers & Watchers
    void closeMore();
    void clear();
    // Hardcore mode: the PC's keyboard and mouse are locked (a red bar with Unlock PC), and until when.
    void setLocked(bool locked, const QString &text);
    // The questions tasks wait on, one card each with Approve and Deny, gone once settled.
    void addApproval(quint64 id, const QString &agent, const QString &tool, const QString &question);
    void settleApproval(quint64 id);
    void clearApprovals();
    // Cross-device continuity sync (Pillar 4): Chat Sessions, Mission Control tasks, Proactive timers & alerts.
    void setSessionsSnapshot(const remote::SessionsSnapshot &snapshot);
    void setMissionSnapshot(const remote::MissionSnapshot &snapshot);
    void setProactiveItems(const QList<remote::RemoteProactiveItem> &items);
    void showProactiveAlert(const remote::RemoteProactiveAlert &alert);
    void dismissProactiveAlert();

signals:
    void askRequested(const QString &text);
    void askWithFilesRequested(const QString &text, const QStringList &filePaths);
    void cancelRequested();
    void talkPressed();
    void talkReleased();
    void forgetRequested();
    void unlockRequested();
    void approvalAnswered(quint64 id, bool allow);
    void handsFreeChanged(bool enabled);
    void liveRequested();
    void liveGuideRequested();
    void directLiveRequested();
    void phoneLiveSetupRequested();
    void sessionActionRequested(const QString &action, const QString &target, const QString &arg, bool allow);
    void missionActionRequested(const QString &action, quint64 id, const QString &arg);
    void proactiveActionRequested(const QString &action, const QString &target, const QString &arg, bool allow);

protected:
    void resizeEvent(QResizeEvent *event) override;

private:
    void submit();
    void chooseFiles();
    void flushReplyLayout();
    void refreshFileStrip();
    // Large and centred while there is room and no conversation; a row with a small core once there is a conversation,
    // or when the page is short (the keyboard is up), so the core never covers its own title.
    void layoutPresence();
    void refreshIcons();
    QWidget *buildMoreSheet();
    QWidget *buildHubSheet();
    void rebuildSessionsList();
    void rebuildMissionList();
    void rebuildProactiveList();
    void updateHubBadge();

    ThemeTokens tokens_;
    QStackedWidget *views_{nullptr};
    QWidget *chatView_{nullptr};
    QWidget *moreSheet_{nullptr};
    QWidget *hubSheet_{nullptr};
    QPushButton *hubButton_{nullptr};
    QStackedWidget *hubTabs_{nullptr};
    QPushButton *hubTabChats_{nullptr};
    QPushButton *hubTabMission_{nullptr};
    QPushButton *hubTabProactive_{nullptr};
    QLineEdit *sessionSearchEdit_{nullptr};
    QVBoxLayout *sessionsListLayout_{nullptr};
    QLabel *missionSummaryLabel_{nullptr};
    QLineEdit *missionAddEdit_{nullptr};
    QVBoxLayout *missionListLayout_{nullptr};
    QLineEdit *timerDurEdit_{nullptr};
    QLineEdit *timerLabelEdit_{nullptr};
    QVBoxLayout *proactiveListLayout_{nullptr};
    QFrame *proactiveAlertBar_{nullptr};
    QLabel *proactiveAlertLabel_{nullptr};
    remote::SessionsSnapshot sessionsSnap_{.includeTurns = false};
    remote::MissionSnapshot missionSnap_;
    QList<remote::RemoteProactiveItem> proactiveItems_;
    QPushButton *handsFreeButton_{nullptr};
    ElidedLabel *status_{nullptr};      // cut with "…" to the width there is, never wider than the phone
    NexaCoreWidget *brandCore_{nullptr};
    QWidget *presence_{nullptr};
    QBoxLayout *presenceLayout_{nullptr};
    NexaCoreWidget *core_{nullptr};
    QWidget *presenceText_{nullptr};
    QLabel *title_{nullptr};
    QLabel *hint_{nullptr};
    QFrame *lockBar_{nullptr};
    QLabel *lockText_{nullptr};
    QPushButton *unlock_{nullptr};
    QWidget *approvals_{nullptr};
    QVBoxLayout *approvalsLayout_{nullptr};
    QListWidget *messages_{nullptr};
    MessageDelegate *delegate_{nullptr};
    QWidget *fileStrip_{nullptr};
    QHBoxLayout *fileChips_{nullptr};
    QStringList pendingFiles_;
    QLineEdit *input_{nullptr};
    QToolButton *attach_{nullptr};
    QToolButton *send_{nullptr};
    QPushButton *liveButton_{nullptr};
    QToolButton *more_{nullptr};
    QWidget *talkRow_{nullptr};
    NexaCoreButton *talk_{nullptr};
    QLabel *talkHint_{nullptr};
    QListWidgetItem *reply_{nullptr};
    QTimer replyLayoutTimer_;
    QColor lastTitleColor_;
    CoreMode mode_{CoreMode::Idle};
    bool busy_{false};
    bool liveActive_{false};
    bool handsFree_{false};
    bool recording_{false};
    bool compact_{false};
    bool presenceLaidOut_{false};       // the presence has been arranged once (large and centred, or a row)
};

} // namespace nexa
