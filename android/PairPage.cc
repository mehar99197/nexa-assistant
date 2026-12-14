#include "PairPage.h"

#include "remote/RemoteClient.h"
#include "ui/NexaCoreWidget.h"
#include "ui/NexaTheme.h"

#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QScrollArea>
#include <QScroller>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

// Formats a 95-char SHA-256 colon-hex fingerprint into 4 balanced 8-byte lines (23 chars each) so it
// never overflows narrow 360px mobile screens while keeping every byte easy to compare at a glance.
QString formatFingerprintBlock(const QString &fp) {
    QString out = fp.trimmed();
    for (const int splitAt : {23, 47, 71}) {
        if (splitAt < out.size() && out.at(splitAt) == u':') out[splitAt] = u'\n';
    }
    return out;
}

} // namespace

PairPage::PairPage(QWidget *parent) : QWidget(parent) {
    // Everything sits in a scroll area: in landscape, or with the keyboard up, a phone's screen is
    // shorter than this form, and a word-wrapped label must never be drawn under the field below it.
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    scroll_ = new QScrollArea(this);
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    QScroller::grabGesture(scroll_->viewport(), QScroller::TouchGesture);
    outer->addWidget(scroll_);
    auto *form = new QWidget(scroll_);
    scroll_->setWidget(form);

    auto *layout = new QVBoxLayout(form);
    layout->setContentsMargins(20, 20, 20, 24);
    layout->setSpacing(11);

    // Static brand core at rest: 0% background CPU while typing on Android's virtual keyboard.
    auto *core = new NexaCoreWidget(this);
    core->setShowNodes(true);
    core->setDiameter(104);
    core->setAnimated(false);
    layout->addWidget(core, 0, Qt::AlignHCenter);

    auto *title = new QLabel(tr("Pair with Nexa"), this);
    QFont titleFont = NexaTheme::scaled(title->font(), 1.55);
    titleFont.setBold(true);
    title->setFont(titleFont);
    title->setAlignment(Qt::AlignHCenter);
    layout->addWidget(title);

    auto *hint = new QLabel(tr("On the PC, open Settings → Remote and press \"Pair a phone\". "
                               "Type the address under the QR code and the six-digit code — "
                               "or paste the whole link."), this);
    hint->setObjectName(u"pairSubtitle"_s);
    hint->setWordWrap(true);
    hint->setAlignment(Qt::AlignHCenter);
    hint->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    layout->addWidget(hint);

    // Quick connection mode chips (3x2 QGridLayout so 360px phones never overflow; QToolButton keeps Pair first).
    auto *presetRow = new QGridLayout;
    presetRow->setSpacing(6);
    const std::tuple<QString, QString, QString> presets[] = {
        {tr("Wi-Fi"), tr("192.168.0.10:7777 or the link"), {}},
        {tr("Tailscale"), u"https://100.x.x.x:7777"_s, {}},
        {tr("Domain"), u"https://nexa.yourdomain.com"_s, {}},
        {tr("ngrok"), u"https://your-name.ngrok-free.app"_s, {}},
        {tr("USB"), u"localhost:7777"_s, u"localhost:7777"_s},
    };
    int pIdx = 0;
    for (const auto &[label, ph, fill] : presets) {
        auto *chip = new QToolButton(this);
        chip->setText(label);
        chip->setObjectName(u"pairPresetChip"_s);
        chip->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        chip->setAutoRaise(false);
        chip->setCursor(Qt::PointingHandCursor);
        connect(chip, &QToolButton::clicked, this, [this, ph, fill] {
            address_->setPlaceholderText(ph);
            if (!fill.isEmpty()) address_->setText(fill);
            address_->setFocus();
        });
        presetRow->addWidget(chip, pIdx / 3, pIdx % 3);
        ++pIdx;
    }
    layout->addLayout(presetRow);

    address_ = new QLineEdit(this);
    address_->setObjectName(u"pairInput"_s);
    address_->setPlaceholderText(tr("192.168.0.10:7777 or the link"));
    address_->setInputMethodHints(Qt::ImhUrlCharactersOnly | Qt::ImhNoAutoUppercase | Qt::ImhNoPredictiveText);
    address_->setClearButtonEnabled(true);
    layout->addWidget(address_);

    code_ = new QLineEdit(this);
    code_->setObjectName(u"pairInput"_s);
    code_->setPlaceholderText(tr("Six-digit code"));
    code_->setInputMethodHints(Qt::ImhDigitsOnly);
    code_->setMaxLength(6);
    code_->setValidator(new QRegularExpressionValidator(QRegularExpression(u"\\d{0,6}"_s), code_));
    layout->addWidget(code_);

    name_ = new QLineEdit(this);
    name_->setObjectName(u"pairInput"_s);
    name_->setPlaceholderText(tr("This phone's name on the PC"));
    layout->addWidget(name_);

    // Inline non-blocking TLS certificate verification card (replaces modal QMessageBox::exec(), which
    // triggers ANRs during Android keyboard/SSL transitions). Uses QToolButton so pair_ stays the first
    // QPushButton, and sits above error_ so error_ stays the last QLabel on PairPage.
    trustCard_ = new QFrame(this);
    trustCard_->setObjectName(u"trustCard"_s);
    auto *trustLay = new QVBoxLayout(trustCard_);
    trustLay->setContentsMargins(14, 12, 14, 12);
    trustLay->setSpacing(8);
    trustTitle_ = new QLabel(tr("Is this your Nexa PC?"), trustCard_);
    trustTitle_->setObjectName(u"trustTitle"_s);
    trustTitle_->setWordWrap(true);
    trustFingerprint_ = new QLabel(trustCard_);
    trustFingerprint_->setObjectName(u"trustFingerprint"_s);
    trustFingerprint_->setAlignment(Qt::AlignCenter);
    trustFingerprint_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *trustHint = new QLabel(tr("Compare this SHA-256 fingerprint with Settings → Remote on your PC. "
                                    "Trust it only if they match."), trustCard_);
    trustHint->setObjectName(u"trustHint"_s);
    trustHint->setWordWrap(true);
    auto *trustBtns = new QHBoxLayout;
    trustBtns->setSpacing(8);
    auto *trustCancel = new QToolButton(trustCard_);
    trustCancel->setObjectName(u"trustCancelButton"_s);
    trustCancel->setText(tr("Cancel"));
    trustCancel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    trustCancel->setCursor(Qt::PointingHandCursor);
    auto *trustAccept = new QToolButton(trustCard_);
    trustAccept->setObjectName(u"trustAcceptButton"_s);
    trustAccept->setText(tr("Trust && Pair"));
    trustAccept->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    trustAccept->setCursor(Qt::PointingHandCursor);
    trustBtns->addWidget(trustCancel, 1);
    trustBtns->addWidget(trustAccept, 2);
    trustLay->addWidget(trustTitle_);
    trustLay->addWidget(trustFingerprint_);
    trustLay->addWidget(trustHint);
    trustLay->addLayout(trustBtns);
    trustCard_->hide();
    layout->addWidget(trustCard_);

    error_ = new QLabel(this);
    error_->setObjectName(u"pairError"_s);
    error_->setWordWrap(true);
    error_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    layout->addWidget(error_);

    pair_ = new QPushButton(tr("Pair"), this);
    pair_->setObjectName(u"primary"_s);
    pair_->setDefault(true);
    layout->addWidget(pair_);

    // QToolButton (not QPushButton / QLabel) keeps pair_ as the first QPushButton and error_ as the last QLabel.
    auto *standaloneBtn = new QToolButton(this);
    standaloneBtn->setObjectName(u"standaloneAssistantBtn"_s);
    standaloneBtn->setText(tr("Use On-Device Assistant (No PC)"));
    standaloneBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    standaloneBtn->setMinimumHeight(40);
    standaloneBtn->setAutoRaise(false);
    standaloneBtn->setCursor(Qt::PointingHandCursor);
    connect(standaloneBtn, &QToolButton::clicked, this, &PairPage::standaloneRequested);
    layout->addWidget(standaloneBtn);
    layout->addStretch();

    connect(trustAccept, &QToolButton::clicked, this, [this] {
        hideTrust();
        setBusy(true);
        emit trustAccepted();
    });
    connect(trustCancel, &QToolButton::clicked, this, [this] {
        hideTrust();
        setBusy(false);
        emit trustCancelled();
    });

    // A pasted link brings its code along.
    connect(address_, &QLineEdit::textChanged, this, [this](const QString &text) {
        const std::optional<RemoteEndpoint> endpoint = RemoteEndpoint::parse(text);
        if (endpoint && !endpoint->code.isEmpty()) code_->setText(endpoint->code);
    });
    connect(pair_, &QPushButton::clicked, this, &PairPage::submit);
    connect(code_, &QLineEdit::returnPressed, this, &PairPage::submit);
    connect(address_, &QLineEdit::returnPressed, code_, qOverload<>(&QWidget::setFocus));
}

void PairPage::setAddress(const QString &address) {
    address_->setText(address);
}

void PairPage::setDeviceName(const QString &name) {
    name_->setText(name);
}

QString PairPage::deviceName() const {
    return name_->text().trimmed();
}

void PairPage::setBusy(bool busy) {
    if (!busy) hideTrust();
    address_->setEnabled(!busy);
    code_->setEnabled(!busy);
    name_->setEnabled(!busy);
    pair_->setEnabled(!busy);
    pair_->setText(busy ? tr("Pairing…") : tr("Pair"));
}

void PairPage::setError(const QString &text) {
    error_->setText(text);
    error_->setVisible(!text.isEmpty());
}

void PairPage::askTrust(const QString &host, const QString &fingerprint) {
    setError({});
    trustTitle_->setText(tr("Verify Nexa at %1").arg(host));
    trustFingerprint_->setText(formatFingerprintBlock(fingerprint));
    trustFingerprint_->setProperty("rawFingerprint", fingerprint);
    address_->setEnabled(false);
    code_->setEnabled(false);
    name_->setEnabled(false);
    pair_->hide();
    trustCard_->show();
    if (scroll_) {
        QTimer::singleShot(0, this, [this] {
            if (scroll_ && trustCard_ && trustCard_->isVisible()) scroll_->ensureWidgetVisible(trustCard_);
        });
    }
}

void PairPage::hideTrust() {
    if (trustCard_) trustCard_->hide();
    if (pair_) pair_->show();
    if (address_) address_->setEnabled(true);
    if (code_) code_->setEnabled(true);
    if (name_) name_->setEnabled(true);
}

void PairPage::submit() {
    setError({});
    const QString address = address_->text().trimmed();
    const QString code = code_->text().trimmed();
    if (address.isEmpty()) {
        setError(tr("Where is Nexa? Type the address shown under the QR code."));
        address_->setFocus();
        return;
    }
    if (code.size() != 6) {
        setError(tr("The code has six digits."));
        code_->setFocus();
        return;
    }
    emit pairRequested(address, code, deviceName());
}

} // namespace nexa
