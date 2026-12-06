#include "ConnectPage.h"

#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScroller>
#include <QSignalBlocker>
#include <QVBoxLayout>

using namespace Qt::StringLiterals;

namespace nexa {

ConnectPage::ConnectPage(QWidget *parent) : QWidget(parent) {
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    // Compact header bar.
    auto *header = new QHBoxLayout;
    header->setContentsMargins(12, 10, 12, 8);
    header->setSpacing(8);
    auto *back = new QPushButton(tr("← Back"), this);
    back->setObjectName(u"topChip"_s);
    back->setCursor(Qt::PointingHandCursor);
    connect(back, &QPushButton::clicked, this, &ConnectPage::backClicked);
    auto *title = new QLabel(tr("Connect & Call"), this);
    title->setStyleSheet(u"font-size: 16px; font-weight: 700;"_s);
    header->addWidget(back);
    header->addWidget(title);
    header->addStretch(1);
    outer->addLayout(header);

    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    QScroller::grabGesture(scroll->viewport(), QScroller::TouchGesture);
    outer->addWidget(scroll, 1);

    auto *body = new QWidget(scroll);
    scroll->setWidget(body);
    auto *lay = new QVBoxLayout(body);
    lay->setContentsMargins(14, 6, 14, 20);
    lay->setSpacing(12);

    statusBanner_ = new QLabel(body);
    statusBanner_->setWordWrap(true);
    statusBanner_->setStyleSheet(u"padding: 10px; border-radius: 8px; border: 1px solid #2A323D;"_s);
    lay->addWidget(statusBanner_);

    // 1. Connection method selector (2x3 grid fits 360px comfortably).
    auto *routeTag = new QLabel(tr("CONNECTION MODE"), body);
    routeTag->setObjectName(u"sectionTag"_s);
    lay->addWidget(routeTag);

    auto *group = new QButtonGroup(body);
    group->setExclusive(true);
    auto *grid = new QGridLayout;
    grid->setSpacing(6);
    const std::pair<QString, QString> modes[] = {
        {u"auto"_s, tr("Auto (Best)")},
        {u"lan"_s, tr("Wi-Fi / LAN")},
        {u"tailscale"_s, tr("Tailscale")},
        {u"cloudflare"_s, tr("Domain / CF")},
        {u"ngrok"_s, tr("ngrok")},
        {u"adb"_s, tr("USB (adb)")},
    };
    int idx = 0;
    for (const auto &[key, label] : modes) {
        auto *btn = new QPushButton(label, body);
        btn->setObjectName(u"personaCard"_s);
        btn->setCheckable(true);
        btn->setAutoExclusive(false);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setMinimumHeight(38);
        group->addButton(btn);
        routeBtns_.insert(key, btn);
        grid->addWidget(btn, idx / 2, idx % 2);
        ++idx;
    }
    lay->addLayout(grid);

    learnedLabel_ = new QLabel(body);
    learnedLabel_->setWordWrap(true);
    learnedLabel_->setObjectName(u"mutedCaption"_s);
    lay->addWidget(learnedLabel_);

    // 2. Saved custom addresses for away-from-home routes.
    auto *addrTag = new QLabel(tr("ROUTE ADDRESSES (OPTIONAL OVERRIDES)"), body);
    addrTag->setObjectName(u"sectionTag"_s);
    lay->addWidget(addrTag);

    const auto makeField = [&](const QString &caption, const QString &placeholder) {
        auto *lbl = new QLabel(caption, body);
        lbl->setObjectName(u"mutedCaption"_s);
        auto *edit = new QLineEdit(body);
        edit->setPlaceholderText(placeholder);
        edit->setClearButtonEnabled(true);
        edit->setInputMethodHints(Qt::ImhUrlCharactersOnly | Qt::ImhNoAutoUppercase | Qt::ImhNoPredictiveText);
        lay->addWidget(lbl);
        lay->addWidget(edit);
        return edit;
    };
    tailscaleEdit_ = makeField(tr("Tailscale address:"), u"https://100.x.x.x:7777"_s);
    domainEdit_ = makeField(tr("Custom domain / Cloudflare URL:"), u"https://nexa.yourdomain.com"_s);
    ngrokEdit_ = makeField(tr("ngrok tunnel URL:"), u"https://your-name.ngrok-free.app"_s);

    auto *saveBtn = new QPushButton(tr("Save && Connect"), body);
    saveBtn->setObjectName(u"primary"_s);
    saveBtn->setCursor(Qt::PointingHandCursor);
    saveBtn->setMinimumHeight(42);
    connect(saveBtn, &QPushButton::clicked, this, &ConnectPage::emitApply);
    lay->addWidget(saveBtn);

    // 3. Call System section.
    auto *callTag = new QLabel(tr("CALL SYSTEM"), body);
    callTag->setObjectName(u"sectionTag"_s);
    lay->addWidget(callTag);

    inAppCallBtn_ = new QPushButton(tr("Start Live Voice Call (In-App)"), body);
    inAppCallBtn_->setObjectName(u"callAnswer"_s);
    inAppCallBtn_->setCursor(Qt::PointingHandCursor);
    inAppCallBtn_->setMinimumHeight(44);
    connect(inAppCallBtn_, &QPushButton::clicked, this, [this] {
        emitApply();
        emit startInAppCallRequested();
    });
    lay->addWidget(inAppCallBtn_);

    pstnCallBtn_ = new QPushButton(tr("Call My Phone Number (Twilio PSTN)"), body);
    pstnCallBtn_->setObjectName(u"topChip"_s);
    pstnCallBtn_->setCursor(Qt::PointingHandCursor);
    pstnCallBtn_->setMinimumHeight(40);
    connect(pstnCallBtn_, &QPushButton::clicked, this, &ConnectPage::startPstnCallRequested);
    lay->addWidget(pstnCallBtn_);

    auto *numLbl = new QLabel(tr("Direct dial number (your Nexa Twilio number):"), body);
    numLbl->setObjectName(u"mutedCaption"_s);
    lay->addWidget(numLbl);
    auto *dialRow = new QHBoxLayout;
    dialRow->setSpacing(6);
    callNumberEdit_ = new QLineEdit(body);
    callNumberEdit_->setPlaceholderText(u"+15551234567"_s);
    callNumberEdit_->setInputMethodHints(Qt::ImhDialableCharactersOnly);
    dialBtn_ = new QPushButton(tr("Dial"), body);
    dialBtn_->setObjectName(u"topChip"_s);
    dialBtn_->setCursor(Qt::PointingHandCursor);
    connect(dialBtn_, &QPushButton::clicked, this, [this] {
        emitApply();
        emit dialNumberRequested(callNumberEdit_->text().trimmed());
    });
    dialRow->addWidget(callNumberEdit_, 1);
    dialRow->addWidget(dialBtn_);
    lay->addLayout(dialRow);

    continuousCheck_ = new QCheckBox(tr("Continuous hands-free voice during calls"), body);
    parallelCheck_ = new QCheckBox(tr("Run work tasks side-by-side while talking"), body);
    autoSummaryCheck_ = new QCheckBox(tr("Auto-summarize our talk when call ends"), body);
    for (QCheckBox *cb : {continuousCheck_, parallelCheck_, autoSummaryCheck_}) {
        cb->setChecked(true);
        lay->addWidget(cb);
    }

    // 4. Last Call Summary viewer.
    auto *sumTag = new QLabel(tr("CALL SUMMARY"), body);
    sumTag->setObjectName(u"sectionTag"_s);
    lay->addWidget(sumTag);

    summaryView_ = new QPlainTextEdit(body);
    summaryView_->setReadOnly(true);
    summaryView_->setFixedHeight(130);
    summaryView_->setPlaceholderText(tr("Your call recap, key points, and side-by-side tasks will appear here."));
    lay->addWidget(summaryView_);

    auto *sumBtns = new QHBoxLayout;
    sumBtns->setSpacing(8);
    auto *refreshSum = new QPushButton(tr("Summarize Now"), body);
    refreshSum->setObjectName(u"topChip"_s);
    connect(refreshSum, &QPushButton::clicked, this, &ConnectPage::summarizeNowRequested);
    auto *copySum = new QPushButton(tr("Copy"), body);
    copySum->setObjectName(u"topChip"_s);
    connect(copySum, &QPushButton::clicked, this, [this] {
        if (QClipboard *cb = QApplication::clipboard()) cb->setText(summaryView_->toPlainText());
    });
    sumBtns->addWidget(refreshSum);
    sumBtns->addWidget(copySum);
    sumBtns->addStretch(1);
    lay->addLayout(sumBtns);

    fpLabel_ = new QLabel(body);
    fpLabel_->setWordWrap(true);
    fpLabel_->setObjectName(u"mutedCaption"_s);
    lay->addWidget(fpLabel_);
    lay->addStretch(1);
}

void ConnectPage::load(const State &s) {
    setConnectionStatus(s.online, s.activeVia);
    for (auto it = routeBtns_.cbegin(); it != routeBtns_.cend(); ++it) {
        const QSignalBlocker b(it.value());
        it.value()->setChecked(it.key() == s.preferredRoute);
    }
    if (!routeBtns_.contains(s.preferredRoute) && routeBtns_.contains(u"auto"_s)) {
        routeBtns_[u"auto"_s]->setChecked(true);
    }
    tailscaleEdit_->setText(s.customTailscale);
    domainEdit_->setText(s.customDomain);
    ngrokEdit_->setText(s.customNgrok);
    callNumberEdit_->setText(s.callNumber);
    continuousCheck_->setChecked(s.continuousListen);
    parallelCheck_->setChecked(s.parallelWork);
    autoSummaryCheck_->setChecked(s.autoSummary);
    summaryView_->setPlainText(s.lastSummary);

    QStringList lines;
    if (!s.primaryAddress.isEmpty()) lines.append(tr("Paired: %1").arg(s.primaryAddress));
    for (const RemoteRoute &r : s.learnedRoutes) {
        lines.append(u"%1: %2"_s.arg(routeName(r.kind), r.url));
    }
    learnedLabel_->setText(lines.isEmpty() ? tr("PC-shared routes appear automatically once connected.")
                                           : tr("Detected PC routes:\n%1").arg(lines.join(u"\n"_s)));
    fpLabel_->setText(s.fingerprint.isEmpty() ? QString()
                                              : tr("Trusted cert: %1").arg(s.fingerprint.left(35) + u"…"_s));
}

void ConnectPage::setLastSummary(const QString &summary) {
    if (summaryView_) summaryView_->setPlainText(summary);
}

void ConnectPage::setConnectionStatus(bool online, const QString &via) {
    if (!statusBanner_) return;
    if (online) {
        const QString route = via.isEmpty() ? tr("Direct") : via;
        statusBanner_->setText(tr("● Connected to PC · via %1").arg(route));
    } else {
        statusBanner_->setText(tr("○ Offline — pick a route below and tap Save & Connect"));
    }
    if (inAppCallBtn_) inAppCallBtn_->setEnabled(online);
    if (pstnCallBtn_) pstnCallBtn_->setEnabled(online);
}

QString ConnectPage::selectedRoute() const {
    for (auto it = routeBtns_.cbegin(); it != routeBtns_.cend(); ++it) {
        if (it.value()->isChecked()) return it.key();
    }
    return u"auto"_s;
}

void ConnectPage::emitApply() {
    emit applyConnectionRequested(selectedRoute(), tailscaleEdit_->text().trimmed(), domainEdit_->text().trimmed(),
                                  ngrokEdit_->text().trimmed(), callNumberEdit_->text().trimmed(),
                                  continuousCheck_->isChecked(), parallelCheck_->isChecked(),
                                  autoSummaryCheck_->isChecked());
}

} // namespace nexa
