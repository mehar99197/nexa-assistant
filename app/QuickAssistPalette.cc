#include "app/QuickAssistPalette.h"

#include "app/AppController.h"
#include "core/ai/ChatRequest.h"
#include "core/ai/ChatStream.h"
#include "core/ai/IAiProvider.h"
#include "core/memory/MemoryStore.h"
#include "proto/KeyMap.h"
#include "system/input/IInputBackend.h"

#include <QApplication>
#include <QClipboard>
#include <QCursor>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QTimer>
#include <QVBoxLayout>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

bool containsArabicOrUrduScript(const QString &text) {
    static const QRegularExpression re(u"[\\x{0600}-\\x{06FF}\\x{0750}-\\x{077F}\\x{FB50}-\\x{FDFF}\\x{FE70}-\\x{FEFF}]"_s);
    return re.match(text).hasMatch();
}

} // namespace

QuickAssistPalette::QuickAssistPalette(AppController *controller, std::function<IInputBackend *()> inputBackend,
                                       QWidget *parent)
    : QDialog(parent, Qt::Dialog | Qt::WindowStaysOnTopHint),
      controller_(controller),
      inputBackend_(std::move(inputBackend)) {
    setObjectName(u"quickAssistPalette"_s);
    setWindowTitle(tr("Nexa Quick Assist"));
    resize(660, 480);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    auto *header = new QHBoxLayout;
    auto *title = new QLabel(tr("✦ Nexa Quick Assist"), this);
    title->setObjectName(u"quickAssistTitle"_s);
    statusLabel_ = new QLabel(tr("Selected or clipboard text"), this);
    statusLabel_->setObjectName(u"sectionNote"_s);
    auto *closeBtn = new QPushButton(tr("Esc"), this);
    closeBtn->setObjectName(u"ghost"_s);
    closeBtn->setToolTip(tr("Close Quick Assist"));
    connect(closeBtn, &QPushButton::clicked, this, &QuickAssistPalette::reject);
    header->addWidget(title);
    header->addStretch();
    header->addWidget(statusLabel_);
    header->addSpacing(8);
    header->addWidget(closeBtn);
    root->addLayout(header);

    warnLabel_ = new QLabel(this);
    warnLabel_->setObjectName(u"quickAssistWarn"_s);
    warnLabel_->setWordWrap(true);
    warnLabel_->hide();
    root->addWidget(warnLabel_);

    sourceEdit_ = new QPlainTextEdit(this);
    sourceEdit_->setObjectName(u"quickAssistSource"_s);
    sourceEdit_->setPlaceholderText(tr("Selected or clipboard text appears here — or paste / type text to work on…"));
    sourceEdit_->setMaximumHeight(120);
    root->addWidget(sourceEdit_);

    auto *actionRow = new QHBoxLayout;
    actionRow->setSpacing(6);
    explainBtn_ = new QPushButton(tr("Explain"), this);
    explainBtn_->setObjectName(u"qaExplain"_s);
    fixBtn_ = new QPushButton(tr("Fix"), this);
    fixBtn_->setObjectName(u"qaFix"_s);
    translateBtn_ = new QPushButton(tr("Translate"), this);
    translateBtn_->setObjectName(u"qaTranslate"_s);
    summarizeBtn_ = new QPushButton(tr("Summarize"), this);
    summarizeBtn_->setObjectName(u"qaSummarize"_s);
    stopBtn_ = new QPushButton(tr("Stop"), this);
    stopBtn_->setObjectName(u"stopAll"_s);
    stopBtn_->hide();
    for (QPushButton *b : {explainBtn_, fixBtn_, translateBtn_, summarizeBtn_}) {
        b->setCursor(Qt::PointingHandCursor);
        actionRow->addWidget(b);
    }
    actionRow->addStretch();
    actionRow->addWidget(stopBtn_);
    root->addLayout(actionRow);

    auto *askRow = new QHBoxLayout;
    askRow->setSpacing(6);
    askEdit_ = new QLineEdit(this);
    askEdit_->setObjectName(u"quickAssistAsk"_s);
    askEdit_->setPlaceholderText(tr("Or ask anything about this text (e.g. “convert to C++20” or “translate to Urdu”)…"));
    askBtn_ = new QPushButton(tr("Ask"), this);
    askBtn_->setObjectName(u"qaAsk"_s);
    askBtn_->setCursor(Qt::PointingHandCursor);
    askRow->addWidget(askEdit_, 1);
    askRow->addWidget(askBtn_);
    root->addLayout(askRow);

    resultEdit_ = new QPlainTextEdit(this);
    resultEdit_->setObjectName(u"quickAssistResult"_s);
    resultEdit_->setReadOnly(true);
    resultEdit_->setPlaceholderText(tr("Choose Explain, Fix, Translate, Summarize, or Ask…"));
    root->addWidget(resultEdit_, 1);

    auto *outRow = new QHBoxLayout;
    outRow->setSpacing(8);
    copyBtn_ = new QPushButton(tr("Copy"), this);
    copyBtn_->setObjectName(u"qaCopy"_s);
    replaceBtn_ = new QPushButton(tr("Replace in app"), this);
    replaceBtn_->setObjectName(u"qaReplace"_s);
    replaceBtn_->setToolTip(tr("Copies the result, returns focus to your previous window, and pastes (Ctrl+V)"));
    openChatBtn_ = new QPushButton(tr("Open in Chat"), this);
    openChatBtn_->setObjectName(u"qaOpenChat"_s);
    for (QPushButton *b : {copyBtn_, replaceBtn_, openChatBtn_}) {
        b->setEnabled(false);
        b->setCursor(Qt::PointingHandCursor);
    }
    outRow->addWidget(copyBtn_);
    outRow->addWidget(replaceBtn_);
    outRow->addStretch();
    outRow->addWidget(openChatBtn_);
    root->addLayout(outRow);

    connect(explainBtn_, &QPushButton::clicked, this, [this] { runAction(ActionKind::Explain); });
    connect(fixBtn_, &QPushButton::clicked, this, [this] { runAction(ActionKind::Fix); });
    connect(translateBtn_, &QPushButton::clicked, this, [this] { runAction(ActionKind::Translate); });
    connect(summarizeBtn_, &QPushButton::clicked, this, [this] { runAction(ActionKind::Summarize); });
    connect(askBtn_, &QPushButton::clicked, this, [this] { runAction(ActionKind::Ask); });
    connect(askEdit_, &QLineEdit::returnPressed, this, [this] { runAction(ActionKind::Ask); });
    connect(stopBtn_, &QPushButton::clicked, this, &QuickAssistPalette::cancelStream);
    connect(copyBtn_, &QPushButton::clicked, this, &QuickAssistPalette::copyResult);
    connect(replaceBtn_, &QPushButton::clicked, this, &QuickAssistPalette::replaceInApp);
    connect(openChatBtn_, &QPushButton::clicked, this, &QuickAssistPalette::openInChat);
}

QuickAssistPalette::~QuickAssistPalette() {
    cancelStream();
}

void QuickAssistPalette::reject() {
    cancelStream();
    QDialog::reject();
}

void QuickAssistPalette::positionOnActiveScreen() {
    const QScreen *scr = QGuiApplication::screenAt(QCursor::pos());
    if (!scr) scr = QGuiApplication::primaryScreen();
    if (!scr) return;
    const QRect avail = scr->availableGeometry();
    const int x = avail.center().x() - width() / 2;
    const int y = avail.top() + std::max(40, (avail.height() - height()) / 3);
    move(std::clamp(x, avail.left() + 8, std::max(avail.left() + 8, avail.right() - width() - 8)),
         std::clamp(y, avail.top() + 8, std::max(avail.top() + 8, avail.bottom() - height() - 8)));
}

void QuickAssistPalette::summon(const std::optional<QString> &explicitText, bool privacyBlocked,
                                const QString &privacyReason) {
    cancelStream();
    hadExternalFocus_ = (QApplication::activeWindow() == nullptr);
    resultEdit_->clear();
    lastPrompt_.clear();
    for (QPushButton *b : {copyBtn_, replaceBtn_, openChatBtn_}) b->setEnabled(false);
    warnLabel_->hide();

    QString grabbed;
    if (privacyBlocked) {
        warnLabel_->setText(tr("Privacy Shield is active (%1) — clipboard text was not read automatically. Paste or "
                               "type non-sensitive text below if needed.")
                                .arg(privacyReason.isEmpty() ? tr("protected window") : privacyReason));
        warnLabel_->show();
        statusLabel_->setText(tr("Privacy Shield protected"));
    } else if (explicitText.has_value()) {
        grabbed = explicitText->trimmed();
        statusLabel_->setText(grabbed.isEmpty() ? tr("Enter text below") : tr("Grabbed selection"));
    } else if (const QClipboard *cb = QGuiApplication::clipboard()) {
        if (cb->supportsSelection()) {
            grabbed = cb->text(QClipboard::Selection).trimmed();
            if (!grabbed.isEmpty()) statusLabel_->setText(tr("Grabbed primary selection"));
        }
        if (grabbed.isEmpty()) {
            grabbed = cb->text(QClipboard::Clipboard).trimmed();
            statusLabel_->setText(grabbed.isEmpty() ? tr("Clipboard is empty — type or paste below")
                                                    : tr("Grabbed from clipboard"));
        }
    }

    if (!grabbed.isEmpty()) {
        if (const QString secretKind = MemoryStore::looksSecret(grabbed); !secretKind.isEmpty()) {
            warnLabel_->setText(tr("Heads-up: the grabbed text looks like %1. Review before sending to an AI provider.")
                                    .arg(secretKind));
            warnLabel_->show();
        }
    }
    sourceEdit_->setPlainText(grabbed);

    positionOnActiveScreen();
    show();
    raise();
    activateWindow();
    if (grabbed.isEmpty()) {
        sourceEdit_->setFocus();
    } else {
        askEdit_->setFocus();
    }
}

void QuickAssistPalette::setSourceText(const QString &text) {
    sourceEdit_->setPlainText(text);
}

QString QuickAssistPalette::sourceText() const {
    return sourceEdit_->toPlainText();
}

void QuickAssistPalette::setAskText(const QString &question) {
    askEdit_->setText(question);
}

QString QuickAssistPalette::askText() const {
    return askEdit_->text();
}

QString QuickAssistPalette::resultText() const {
    return resultEdit_->toPlainText();
}

QString QuickAssistPalette::buildPrompt(ActionKind kind, const QString &selectedText, const QString &customQuestion) {
    const QString text = selectedText.trimmed();
    const QString q = customQuestion.trimmed();
    switch (kind) {
    case ActionKind::Explain:
        return u"Explain the following text or code clearly and concisely:\n\n%1"_s.arg(text);
    case ActionKind::Fix:
        return u"Fix any grammar, spelling, clarity, or code bugs in the following text/code. Output ONLY the "
               "corrected replacement text or code without extra commentary or surrounding markdown fences so it "
               "can be pasted directly:\n\n%1"_s.arg(text);
    case ActionKind::Translate: {
        if (!q.isEmpty()) {
            return u"Translate the following text (%1). Output ONLY the translation:\n\n%2"_s.arg(q, text);
        }
        const QString targetLang = containsArabicOrUrduScript(text) ? u"natural English"_s : u"natural Urdu (اردو)"_s;
        return u"Translate the following text into %1. Output ONLY the translated text:\n\n%2"_s.arg(targetLang, text);
    }
    case ActionKind::Summarize:
        return u"Summarize the following text into crisp, high-signal key points:\n\n%1"_s.arg(text);
    case ActionKind::Ask:
        if (text.isEmpty()) return q;
        return u"%1\n\nContext / selected text:\n%2"_s.arg(
            q.isEmpty() ? u"Help me with this:"_s : q, text);
    }
    return text;
}

void QuickAssistPalette::setStreamingUi(bool streaming) {
    for (QPushButton *b : {explainBtn_, fixBtn_, translateBtn_, summarizeBtn_, askBtn_}) {
        b->setEnabled(!streaming);
    }
    stopBtn_->setVisible(streaming);
    const bool hasResult = !resultEdit_->toPlainText().trimmed().isEmpty();
    for (QPushButton *b : {copyBtn_, replaceBtn_, openChatBtn_}) {
        b->setEnabled(!streaming && hasResult);
    }
}

void QuickAssistPalette::cancelStream() {
    if (stream_) {
        std::shared_ptr<ChatStream> active = std::exchange(stream_, nullptr);
        active->disconnect(this);
        active->cancel();
    }
    setStreamingUi(false);
}

void QuickAssistPalette::runAction(ActionKind kind) {
    cancelStream();
    const QString src = sourceEdit_->toPlainText().trimmed();
    const QString q = askEdit_->text().trimmed();
    if (src.isEmpty() && (kind != ActionKind::Ask || q.isEmpty())) {
        statusLabel_->setText(tr("Enter or select some text first."));
        sourceEdit_->setFocus();
        return;
    }
    if (!controller_) return;

    Result<std::shared_ptr<IAiProvider>> created = controller_->createProvider(ModelChoice{});
    if (!created) {
        statusLabel_->setText(created.error().message);
        resultEdit_->setPlainText(created.error().message);
        return;
    }
    provider_ = std::move(created).value();
    const QString model = controller_->modelFor(ModelChoice{});
    lastPrompt_ = buildPrompt(kind, src, q);

    ChatRequest req = ChatRequestBuilder()
                          .model(model)
                          .system(u"You are Nexa Quick Assist, a fast desktop inline assistant. Follow formatting "
                                  "instructions strictly: when asked for a direct replacement or translation, return "
                                  "only the replacement text without preamble."_s)
                          .user(lastPrompt_)
                          .build();

    resultEdit_->clear();
    statusLabel_->setText(tr("Working…"));
    stream_ = provider_->chat(req);
    setStreamingUi(true);

    const QPointer<QuickAssistPalette> self(this);
    ChatStream *raw = stream_.get();
    connect(raw, &ChatStream::textDelta, this, [self, raw](const QString &delta) {
        if (!self || self->stream_.get() != raw) return;
        self->resultEdit_->moveCursor(QTextCursor::End);
        self->resultEdit_->insertPlainText(delta);
    });
    connect(raw, &ChatStream::finished, this, [self, raw](FinishReason reason) {
        if (!self || self->stream_.get() != raw) return;
        self->stream_.reset();
        self->statusLabel_->setText(reason == FinishReason::Cancelled ? tr("Stopped") : tr("Ready"));
        self->setStreamingUi(false);
    });
    connect(raw, &ChatStream::failed, this, [self, raw](const Error &err) {
        if (!self || self->stream_.get() != raw) return;
        self->stream_.reset();
        self->statusLabel_->setText(tr("Failed"));
        if (self->resultEdit_->toPlainText().trimmed().isEmpty()) {
            self->resultEdit_->setPlainText(err.message);
        }
        self->setStreamingUi(false);
    });
}

void QuickAssistPalette::copyResult() {
    const QString out = resultEdit_->toPlainText();
    if (out.isEmpty()) return;
    if (QClipboard *cb = QGuiApplication::clipboard()) {
        cb->setText(out, QClipboard::Clipboard);
        if (cb->supportsSelection()) cb->setText(out, QClipboard::Selection);
    }
    statusLabel_->setText(tr("Copied to clipboard"));
}

void QuickAssistPalette::replaceInApp() {
    const QString out = resultEdit_->toPlainText();
    if (out.isEmpty()) return;
    if (QClipboard *cb = QGuiApplication::clipboard()) {
        cb->setText(out, QClipboard::Clipboard);
    }
    IInputBackend *backend = inputBackend_ ? inputBackend_() : nullptr;
    if (!backend) {
        statusLabel_->setText(tr("Copied to clipboard — press Ctrl+V in your app"));
        hide();
        emit replacedInApp(false);
        return;
    }

    hide();
    const QPointer<QuickAssistPalette> self(this);
    QTimer::singleShot(replaceDelayMs_, this, [self, backend] {
        const Result<QList<int>> codes = keymap::parseChord(u"ctrl+v"_s);
        if (!codes) {
            if (self) emit self->replacedInApp(false);
            return;
        }
        backend->pressKeys(codes.value(), [self](Result<QString> pasted) {
            if (self) emit self->replacedInApp(pasted.isOk());
        });
    });
}

void QuickAssistPalette::openInChat() {
    const QString out = resultEdit_->toPlainText().trimmed();
    const QString prompt = lastPrompt_.isEmpty() ? sourceEdit_->toPlainText().trimmed() : lastPrompt_;
    if (prompt.isEmpty() && out.isEmpty()) return;
    hide();
    emit openInChatRequested(prompt, out);
}

} // namespace nexa
