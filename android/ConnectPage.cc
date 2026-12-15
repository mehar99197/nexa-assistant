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
#include <QStyle>
#include <QVBoxLayout>

using namespace Qt::StringLiterals;

namespace nexa {

ConnectPage::ConnectPage(QWidget *parent) : QWidget(parent) {
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    // Compact header bar.
    auto *headerBar = new QWidget(this);
    headerBar->setObjectName(u"phoneHeader"_s);
    auto *header = new QHBoxLayout(headerBar);
    header->setContentsMargins(12, 8, 12, 8);
    header->setSpacing(8);
    auto *back = new QPushButton(tr("← Back"), headerBar);
    back->setObjectName(u"topChip"_s);
    back->setCursor(Qt::PointingHandCursor);
    connect(back, &QPushButton::clicked, this, &ConnectPage::backClicked);
    auto *title = new QLabel(tr("Connect & Assistant"), headerBar);
    title->setObjectName(u"connectTitle"_s);
    header->addWidget(back);
    header->addWidget(title);
    header->addStretch(1);
    outer->addWidget(headerBar);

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

    statusCard_ = new QFrame(body);
    statusCard_->setObjectName(u"connectStatusCard"_s);
    auto *statusLay = new QVBoxLayout(statusCard_);
    statusLay->setContentsMargins(12, 10, 12, 10);
    statusBanner_ = new QLabel(statusCard_);
    statusBanner_->setObjectName(u"connectStatusText"_s);
    statusBanner_->setWordWrap(true);
    statusLay->addWidget(statusBanner_);
    lay->addWidget(statusCard_);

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
        btn->setObjectName(u"routeModeBtn"_s);
        btn->setCheckable(true);
        btn->setAutoExclusive(false);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setMinimumHeight(40);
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

    inAppCallBtn_ = new QPushButton(tr("Start Live Voice Call"), body);
    inAppCallBtn_->setObjectName(u"callAnswer"_s);
    inAppCallBtn_->setCursor(Qt::PointingHandCursor);
    inAppCallBtn_->setMinimumHeight(44);
    connect(inAppCallBtn_, &QPushButton::clicked, this, [this] {
        emitApply();
        emit startInAppCallRequested();
    });
    lay->addWidget(inAppCallBtn_);

    // Keep direct SIM tel: dialer optional without any Twilio dependency.
    callNumberEdit_ = nullptr;
    pstnCallBtn_ = nullptr;
    dialBtn_ = nullptr;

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

    // 5. On-Device Android Assistant (Gemini-like voice & screen control).
    auto *assistTag = new QLabel(tr("ON-DEVICE ANDROID ASSISTANT"), body);
    assistTag->setObjectName(u"sectionTag"_s);
    lay->addWidget(assistTag);

    a11yStatusLabel_ = new QLabel(body);
    a11yStatusLabel_->setWordWrap(true);
    a11yStatusLabel_->setObjectName(u"mutedCaption"_s);
    lay->addWidget(a11yStatusLabel_);

    auto *assistSysBtns = new QHBoxLayout;
    assistSysBtns->setSpacing(6);
    auto *a11yBtn = new QPushButton(tr("Screen Control"), body);
    a11yBtn->setObjectName(u"topChip"_s);
    a11yBtn->setCursor(Qt::PointingHandCursor);
    a11yBtn->setToolTip(tr("Open Android Accessibility Settings to enable Nexa Screen & Voice Control"));
    connect(a11yBtn, &QPushButton::clicked, this, &ConnectPage::openAccessibilityRequested);
    auto *defAssistBtn = new QPushButton(tr("Default Assistant"), body);
    defAssistBtn->setObjectName(u"topChip"_s);
    defAssistBtn->setCursor(Qt::PointingHandCursor);
    defAssistBtn->setToolTip(tr("Open Android Digital Assistant settings to set Nexa as your voice assistant"));
    connect(defAssistBtn, &QPushButton::clicked, this, &ConnectPage::openDefaultAssistantRequested);
    assistSysBtns->addWidget(a11yBtn, 1);
    assistSysBtns->addWidget(defAssistBtn, 1);
    lay->addLayout(assistSysBtns);

    auto *presetLbl = new QLabel(tr("On-device AI provider (when away from PC):"), body);
    presetLbl->setObjectName(u"mutedCaption"_s);
    lay->addWidget(presetLbl);
    proStatusLabel_ = new QLabel(body);
    proStatusLabel_->setWordWrap(true);
    proStatusLabel_->setObjectName(u"mutedCaption"_s);
    lay->addWidget(proStatusLabel_);
    auto *presetGrid = new QGridLayout;
    presetGrid->setSpacing(6);
    auto *presetGroup = new QButtonGroup(this);
    presetGroup->setExclusive(true);
    const QList<QPair<QString, QString>> presets{
        {u"nexa-ai"_s, tr("✦ Nexa AI")},
        {u"gemini"_s, tr("Gemini")},
        {u"openrouter"_s, tr("OpenRouter")},
        {u"groq"_s, tr("Groq")},
        {u"openai"_s, tr("OpenAI")},
        {u"custom"_s, tr("Custom")},
    };
    for (int i = 0; i < presets.size(); ++i) {
        auto *btn = new QPushButton(presets[i].second, body);
        btn->setObjectName(u"topChip"_s);
        btn->setCheckable(true);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setMinimumHeight(34);
        const QString id = presets[i].first;
        presetGroup->addButton(btn);
        aiPresetBtns_.insert(id, btn);
        presetGrid->addWidget(btn, i / 3, i % 3);
        connect(btn, &QPushButton::clicked, this, [this, id] {
            if (id == u"nexa-ai"_s) {
                aiBaseUrlEdit_->setText(proBaseUrl_.isEmpty()
                                            ? u"https://nexadownloadmanager.com/api/assistant/v1"_s
                                            : proBaseUrl_);
                aiModelEdit_->setText(proModel_.isEmpty() ? u"nexa-fast"_s : proModel_);
                if (!proLicenseToken_.isEmpty()) aiApiKeyEdit_->setText(proLicenseToken_);
            } else if (id == u"gemini"_s) {
                aiBaseUrlEdit_->setText(u"https://generativelanguage.googleapis.com/v1beta/openai"_s);
                aiModelEdit_->setText(u"gemini-2.5-flash"_s);
            } else if (id == u"openrouter"_s) {
                aiBaseUrlEdit_->setText(u"https://openrouter.ai/api/v1"_s);
                aiModelEdit_->setText(u"google/gemini-2.5-flash"_s);
            } else if (id == u"groq"_s) {
                aiBaseUrlEdit_->setText(u"https://api.groq.com/openai/v1"_s);
                aiModelEdit_->setText(u"llama-3.3-70b-versatile"_s);
            } else if (id == u"openai"_s) {
                aiBaseUrlEdit_->setText(u"https://api.openai.com/v1"_s);
                aiModelEdit_->setText(u"gpt-4o-mini"_s);
            }
        });
    }
    if (aiPresetBtns_.contains(u"gemini"_s)) aiPresetBtns_[u"gemini"_s]->setChecked(true);
    lay->addLayout(presetGrid);

    aiBaseUrlEdit_ = makeField(tr("API Base URL:"), u"https://generativelanguage.googleapis.com/v1beta/openai"_s);
    auto *keyLbl = new QLabel(tr("API Key:"), body);
    keyLbl->setObjectName(u"mutedCaption"_s);
    aiApiKeyEdit_ = new QLineEdit(body);
    aiApiKeyEdit_->setObjectName(u"aiApiKeyEdit"_s);
    aiApiKeyEdit_->setEchoMode(QLineEdit::PasswordEchoOnEdit);
    aiApiKeyEdit_->setPlaceholderText(tr("Paste API key for standalone AI"));
    aiApiKeyEdit_->setClearButtonEnabled(true);
    lay->addWidget(keyLbl);
    lay->addWidget(aiApiKeyEdit_);
    aiModelEdit_ = makeField(tr("Model ID:"), u"gemini-2.5-flash"_s);

    phoneSpeakCheck_ = new QCheckBox(tr("Speak assistant replies aloud on this phone"), body);
    phoneSpeakCheck_->setChecked(true);
    lay->addWidget(phoneSpeakCheck_);

    auto *saveAssistBtn = new QPushButton(tr("Save Assistant Settings"), body);
    saveAssistBtn->setObjectName(u"topChip"_s);
    saveAssistBtn->setCursor(Qt::PointingHandCursor);
    saveAssistBtn->setMinimumHeight(40);
    connect(saveAssistBtn, &QPushButton::clicked, this, [this] {
        emit assistantConfigChanged(selectedAiPreset(), aiBaseUrlEdit_->text().trimmed(),
                                    aiApiKeyEdit_->text().trimmed(), aiModelEdit_->text().trimmed(),
                                    phoneSpeakCheck_->isChecked());
    });
    lay->addWidget(saveAssistBtn);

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
    if (callNumberEdit_) callNumberEdit_->setText(s.callNumber);
    continuousCheck_->setChecked(s.continuousListen);
    parallelCheck_->setChecked(s.parallelWork);
    autoSummaryCheck_->setChecked(s.autoSummary);
    summaryView_->setPlainText(s.lastSummary);
    if (a11yStatusLabel_) {
        a11yStatusLabel_->setText(
            s.accessibilityEnabled
                ? tr("● Phone Screen Control (Accessibility): ENABLED — Nexa can read screens, tap, type & scroll.")
                : tr("○ Phone Screen Control (Accessibility): OFF — enable in Android Settings for full UI control."));
    }
    proBaseUrl_ = s.proBaseUrl;
    proLicenseToken_ = s.proLicenseToken;
    proModel_ = s.proModel;
    if (proStatusLabel_) {
        if (s.proEntitled) {
            const QString who = s.proEmail.isEmpty() ? s.proPlan.toUpper()
                                                     : u"%1 · %2"_s.arg(s.proPlan.toUpper(), s.proEmail);
            proStatusLabel_->setText(
                tr("✦ Nexa %1 detected from your PC — Nexa AI provider auto-configured.").arg(who));
        } else {
            proStatusLabel_->setText(
                tr("Connect to a signed-in Pro / Team PC to auto-activate Nexa AI, or pick any provider below."));
        }
    }
    for (auto it = aiPresetBtns_.cbegin(); it != aiPresetBtns_.cend(); ++it) {
        const QSignalBlocker b(it.value());
        it.value()->setChecked(it.key() == s.aiPreset);
    }
    if (!aiPresetBtns_.contains(s.aiPreset) && aiPresetBtns_.contains(u"gemini"_s)) {
        aiPresetBtns_[u"gemini"_s]->setChecked(true);
    }
    if (aiBaseUrlEdit_) aiBaseUrlEdit_->setText(s.aiBaseUrl);
    if (aiApiKeyEdit_) aiApiKeyEdit_->setText(s.aiApiKey);
    if (aiModelEdit_) aiModelEdit_->setText(s.aiModel);
    if (phoneSpeakCheck_) phoneSpeakCheck_->setChecked(s.phoneSpeakReplies);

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
    if (statusCard_) {
        statusCard_->setProperty("online", online);
        statusCard_->style()->unpolish(statusCard_);
        statusCard_->style()->polish(statusCard_);
        statusCard_->update();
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

QString ConnectPage::selectedAiPreset() const {
    for (auto it = aiPresetBtns_.cbegin(); it != aiPresetBtns_.cend(); ++it) {
        if (it.value()->isChecked()) return it.key();
    }
    return u"gemini"_s;
}

void ConnectPage::emitApply() {
    if (aiBaseUrlEdit_ && aiApiKeyEdit_ && aiModelEdit_ && phoneSpeakCheck_) {
        emit assistantConfigChanged(selectedAiPreset(), aiBaseUrlEdit_->text().trimmed(),
                                    aiApiKeyEdit_->text().trimmed(), aiModelEdit_->text().trimmed(),
                                    phoneSpeakCheck_->isChecked());
    }
    emit applyConnectionRequested(selectedRoute(), tailscaleEdit_->text().trimmed(), domainEdit_->text().trimmed(),
                                  ngrokEdit_->text().trimmed(),
                                  callNumberEdit_ ? callNumberEdit_->text().trimmed() : QString(),
                                  continuousCheck_->isChecked(), parallelCheck_->isChecked(),
                                  autoSummaryCheck_->isChecked());
}

} // namespace nexa
