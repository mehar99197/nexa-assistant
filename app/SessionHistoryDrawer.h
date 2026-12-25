#pragma once

#include <QDockWidget>
#include <QString>

class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPushButton;

namespace nexa {

class SessionStore;

// Persistent searchable multi-chat Session History drawer (QDockWidget) working across all 8
// desktop window designs and staying synchronized with paired Android Phone and Web Remote.
class SessionHistoryDrawer : public QDockWidget {
    Q_OBJECT
public:
    explicit SessionHistoryDrawer(SessionStore *store, QWidget *parent = nullptr);

    void focusSearch();
    void setSearchQuery(const QString &query);
    QString searchQuery() const;
    int visibleSessionCount() const;
    QString selectedSessionId() const;

signals:
    void newChatRequested();
    void sessionActivated(const QString &sessionId);
    void pinRequested(const QString &sessionId, bool pinned);
    void renameRequested(const QString &sessionId, const QString &newTitle);
    void deleteRequested(const QString &sessionId);

private:
    void refresh();
    void onItemClicked(QListWidgetItem *item);
    void showContextMenu(const QPoint &pos);
    void promptRename(const QString &sessionId, const QString &currentTitle);

    SessionStore *store_{nullptr};
    QLabel *countLabel_{nullptr};
    QLineEdit *searchEdit_{nullptr};
    QPushButton *newChatButton_{nullptr};
    QListWidget *list_{nullptr};
    QPushButton *pinButton_{nullptr};
    QPushButton *renameButton_{nullptr};
    QPushButton *deleteButton_{nullptr};
    bool refreshing_{false};
};

} // namespace nexa
