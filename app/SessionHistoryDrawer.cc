#include "app/SessionHistoryDrawer.h"

#include "core/session/SessionStore.h"

#include <QDateTime>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr int kSessionIdRole = Qt::UserRole + 1;
constexpr int kSessionPinnedRole = Qt::UserRole + 2;
constexpr int kSessionTitleRole = Qt::UserRole + 3;

QString formatWhen(qint64 epochMs) {
    if (epochMs <= 0) return {};
    const QDateTime dt = QDateTime::fromMSecsSinceEpoch(epochMs);
    const QDate today = QDate::currentDate();
    if (dt.date() == today) return dt.toString(u"HH:mm"_s);
    if (dt.date() == today.addDays(-1)) return QObject::tr("Yesterday");
    return dt.toString(u"d MMM"_s);
}

} // namespace

SessionHistoryDrawer::SessionHistoryDrawer(SessionStore *store, QWidget *parent)
    : QDockWidget(tr("Chats"), parent), store_(store) {
    setObjectName(u"sessionHistoryDock"_s);
    setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea | Qt::BottomDockWidgetArea);
    setFeatures(QDockWidget::DockWidgetClosable);

    auto *titleBar = new QWidget(this);
    titleBar->setObjectName(u"dockTitle"_s);
    auto *titleRow = new QHBoxLayout(titleBar);
    titleRow->setContentsMargins(14, 10, 14, 10);
    auto *titleText = new QLabel(tr("Chat History"), titleBar);
    titleText->setObjectName(u"dockTitleText"_s);
    countLabel_ = new QLabel(titleBar);
    countLabel_->setObjectName(u"dockTitleNote"_s);
    titleRow->addWidget(titleText);
    titleRow->addStretch();
    titleRow->addWidget(countLabel_);
    setTitleBarWidget(titleBar);

    auto *body = new QWidget(this);
    body->setObjectName(u"sessionHistoryBody"_s);
    body->setMinimumWidth(240);
    auto *col = new QVBoxLayout(body);
    col->setContentsMargins(10, 10, 10, 10);
    col->setSpacing(8);

    auto *topRow = new QHBoxLayout;
    topRow->setSpacing(6);
    searchEdit_ = new QLineEdit(body);
    searchEdit_->setObjectName(u"sessionSearch"_s);
    searchEdit_->setPlaceholderText(tr("Search chats & messages…"));
    searchEdit_->setClearButtonEnabled(true);
    newChatButton_ = new QPushButton(tr("+ New"), body);
    newChatButton_->setObjectName(u"sessionNewButton"_s);
    newChatButton_->setCursor(Qt::PointingHandCursor);
    newChatButton_->setToolTip(tr("Start a new chat session (Ctrl+N)"));
    topRow->addWidget(searchEdit_, 1);
    topRow->addWidget(newChatButton_);
    col->addLayout(topRow);

    list_ = new QListWidget(body);
    list_->setObjectName(u"sessionHistoryList"_s);
    list_->setSelectionMode(QAbstractItemView::SingleSelection);
    list_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list_->setWordWrap(true);
    list_->setContextMenuPolicy(Qt::CustomContextMenu);
    col->addWidget(list_, 1);

    auto *actionsRow = new QHBoxLayout;
    actionsRow->setSpacing(6);
    pinButton_ = new QPushButton(tr("Pin"), body);
    pinButton_->setObjectName(u"ghost"_s);
    renameButton_ = new QPushButton(tr("Rename"), body);
    renameButton_->setObjectName(u"ghost"_s);
    deleteButton_ = new QPushButton(tr("Delete"), body);
    deleteButton_->setObjectName(u"ghost"_s);
    actionsRow->addWidget(pinButton_, 1);
    actionsRow->addWidget(renameButton_, 1);
    actionsRow->addWidget(deleteButton_, 1);
    col->addLayout(actionsRow);

    setWidget(body);

    connect(searchEdit_, &QLineEdit::textChanged, this, [this] { refresh(); });
    connect(newChatButton_, &QPushButton::clicked, this, &SessionHistoryDrawer::newChatRequested);
    connect(list_, &QListWidget::itemClicked, this, &SessionHistoryDrawer::onItemClicked);
    connect(list_, &QListWidget::itemActivated, this, &SessionHistoryDrawer::onItemClicked);
    connect(list_, &QListWidget::customContextMenuRequested, this, &SessionHistoryDrawer::showContextMenu);
    connect(list_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *cur, QListWidgetItem *) {
        const bool has = cur != nullptr && !cur->data(kSessionIdRole).toString().isEmpty();
        pinButton_->setEnabled(has);
        renameButton_->setEnabled(has);
        deleteButton_->setEnabled(has);
        if (has) {
            pinButton_->setText(cur->data(kSessionPinnedRole).toBool() ? tr("Unpin") : tr("Pin"));
        }
    });

    connect(pinButton_, &QPushButton::clicked, this, [this] {
        QListWidgetItem *cur = list_->currentItem();
        if (!cur) return;
        const QString id = cur->data(kSessionIdRole).toString();
        if (id.isEmpty()) return;
        emit pinRequested(id, !cur->data(kSessionPinnedRole).toBool());
    });
    connect(renameButton_, &QPushButton::clicked, this, [this] {
        QListWidgetItem *cur = list_->currentItem();
        if (!cur) return;
        const QString id = cur->data(kSessionIdRole).toString();
        if (id.isEmpty()) return;
        promptRename(id, cur->data(kSessionTitleRole).toString());
    });
    connect(deleteButton_, &QPushButton::clicked, this, [this] {
        QListWidgetItem *cur = list_->currentItem();
        if (!cur) return;
        const QString id = cur->data(kSessionIdRole).toString();
        if (id.isEmpty()) return;
        emit deleteRequested(id);
    });

    if (store_) {
        connect(store_, &SessionStore::changed, this, &SessionHistoryDrawer::refresh);
        connect(store_, &SessionStore::activeSessionChanged, this, [this] { refresh(); });
    }
    refresh();
}

void SessionHistoryDrawer::focusSearch() {
    show();
    raise();
    searchEdit_->setFocus();
    searchEdit_->selectAll();
}

void SessionHistoryDrawer::setSearchQuery(const QString &query) {
    searchEdit_->setText(query);
}

QString SessionHistoryDrawer::searchQuery() const {
    return searchEdit_->text();
}

int SessionHistoryDrawer::visibleSessionCount() const {
    int count = 0;
    for (int i = 0; i < list_->count(); ++i) {
        if (!list_->item(i)->data(kSessionIdRole).toString().isEmpty()) ++count;
    }
    return count;
}

QString SessionHistoryDrawer::selectedSessionId() const {
    const QListWidgetItem *cur = list_->currentItem();
    return cur ? cur->data(kSessionIdRole).toString() : QString();
}

void SessionHistoryDrawer::onItemClicked(QListWidgetItem *item) {
    if (refreshing_ || !item) return;
    const QString id = item->data(kSessionIdRole).toString();
    if (id.isEmpty()) return;
    emit sessionActivated(id);
}

void SessionHistoryDrawer::promptRename(const QString &sessionId, const QString &currentTitle) {
    bool ok = false;
    const QString updated =
        QInputDialog::getText(this, tr("Rename chat"), tr("New title:"), QLineEdit::Normal, currentTitle, &ok).trimmed();
    if (ok && !updated.isEmpty() && updated != currentTitle) {
        emit renameRequested(sessionId, updated);
    }
}

void SessionHistoryDrawer::showContextMenu(const QPoint &pos) {
    QListWidgetItem *item = list_->itemAt(pos);
    if (!item) return;
    const QString id = item->data(kSessionIdRole).toString();
    if (id.isEmpty()) return;
    const bool pinned = item->data(kSessionPinnedRole).toBool();
    const QString title = item->data(kSessionTitleRole).toString();

    QMenu menu(this);
    menu.addAction(tr("Open chat"), this, [this, id] { emit sessionActivated(id); });
    menu.addAction(pinned ? tr("Unpin") : tr("Pin to top"), this,
                   [this, id, pinned] { emit pinRequested(id, !pinned); });
    menu.addAction(tr("Rename…"), this, [this, id, title] { promptRename(id, title); });
    menu.addSeparator();
    menu.addAction(tr("Delete chat"), this, [this, id] { emit deleteRequested(id); });
    menu.exec(list_->viewport()->mapToGlobal(pos));
}

void SessionHistoryDrawer::refresh() {
    refreshing_ = true;
    const QSignalBlocker blocker(list_);
    list_->clear();

    if (!store_) {
        countLabel_->setText(tr("0"));
        pinButton_->setEnabled(false);
        renameButton_->setEnabled(false);
        deleteButton_->setEnabled(false);
        refreshing_ = false;
        return;
    }

    const QString query = searchEdit_->text().trimmed();
    const QList<SessionSummary> summaries = store_->listSummaries(query);
    const QString activeId = store_->activeSessionId();
    countLabel_->setText(QString::number(summaries.size()));

    if (summaries.isEmpty()) {
        auto *empty = new QListWidgetItem(query.isEmpty() ? tr("No saved chats yet.")
                                                          : tr("No chats match “%1”.").arg(query),
                                          list_);
        empty->setFlags(Qt::NoItemFlags);
        pinButton_->setEnabled(false);
        renameButton_->setEnabled(false);
        deleteButton_->setEnabled(false);
        refreshing_ = false;
        return;
    }

    QListWidgetItem *activeItem = nullptr;
    for (const SessionSummary &s : summaries) {
        const QString prefix = s.pinned ? u"📌 "_s : QString();
        const QString when = formatWhen(s.updatedMs);
        const QString header = when.isEmpty() ? (prefix + s.title) : u"%1%2  ·  %3"_s.arg(prefix, s.title, when);
        const QString label = u"%1\n%2"_s.arg(header, s.preview);
        auto *item = new QListWidgetItem(label, list_);
        item->setData(kSessionIdRole, s.id);
        item->setData(kSessionPinnedRole, s.pinned);
        item->setData(kSessionTitleRole, s.title);
        item->setToolTip(u"%1 (%2 turn%3)\n%4"_s.arg(s.title)
                             .arg(s.turnCount)
                             .arg(s.turnCount == 1 ? QString() : u"s"_s)
                             .arg(s.preview));
        if (s.id == activeId) activeItem = item;
    }

    if (activeItem) {
        list_->setCurrentItem(activeItem);
        pinButton_->setEnabled(true);
        renameButton_->setEnabled(true);
        deleteButton_->setEnabled(true);
        pinButton_->setText(activeItem->data(kSessionPinnedRole).toBool() ? tr("Unpin") : tr("Pin"));
    } else if (list_->count() > 0) {
        list_->setCurrentRow(0);
        const QListWidgetItem *first = list_->item(0);
        const bool ok = first && !first->data(kSessionIdRole).toString().isEmpty();
        pinButton_->setEnabled(ok);
        renameButton_->setEnabled(ok);
        deleteButton_->setEnabled(ok);
        if (ok) pinButton_->setText(first->data(kSessionPinnedRole).toBool() ? tr("Unpin") : tr("Pin"));
    }
    refreshing_ = false;
}

} // namespace nexa
