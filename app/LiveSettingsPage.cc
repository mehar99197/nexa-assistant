#include "app/LiveSettingsPage.h"

#include "core/live/PrivacyShield.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

void selectData(QComboBox *combo, const QString &value) {
    if (!combo) return;
    const int idx = combo->findData(value);
    combo->setCurrentIndex(idx >= 0 ? idx : 0);
}

QLabel *makeNote(const QString &text, QWidget *parent) {
    auto *label = new QLabel(text, parent);
    label->setWordWrap(true);
    return label;
}

} // namespace

LiveSettingsPage::LiveSettingsPage(QWidget *parent) : LiveSettingsPage(LiveConfig{}, parent) {}

LiveSettingsPage::LiveSettingsPage(const LiveConfig &config, QWidget *parent) : QWidget(parent) {
    buildUi();
    load(config);
}

void LiveSettingsPage::buildUi() {
    auto *column = new QVBoxLayout(this);

    auto *intro = makeNote(
        tr("Nexa Live turns Nexa into a compact, always-on-top floating HUD bar with continuous screen watching "
           "and real-time voice or text control. Summon or exit Live Mode anytime with Ctrl+Space (customizable "
           "in system Global Shortcuts) or the toolbar Live pill. Screen watching and the microphone stay strictly "
           "off at startup and stop immediately whenever you pause or exit Live Mode."),
        this);
    column->addWidget(intro);

    // ---- Engine & Voice ----
    auto *engineBox = new QGroupBox(tr("Live engine && voice"), this);
    auto *engineCol = new QVBoxLayout(engineBox);
    auto *engineForm = new QFormLayout;

    engine_ = new QComboBox(engineBox);
    engine_->setObjectName(u"liveEngine"_s);
    engine_->addItem(tr("Auto (Gemini Live → OpenAI Realtime → active provider)"), u"auto"_s);
    engine_->addItem(tr("Gemini Live (native real-time audio & video WebSocket)"), u"gemini-live"_s);
    engine_->addItem(tr("OpenAI Realtime (native real-time speech & vision WebSocket)"), u"openai-realtime"_s);
    engine_->addItem(tr("Active Nexa provider (Universal high-speed engine)"), u"active-provider"_s);
    engineForm->addRow(tr("Engine:"), engine_);

    geminiModel_ = new QComboBox(engineBox);
    geminiModel_->setObjectName(u"liveGeminiModel"_s);
    geminiModel_->setEditable(true);
    geminiModel_->addItems({
        u"gemini-2.5-flash-native-audio-preview-12-2025"_s,
        u"gemini-2.5-flash-preview-native-audio-dialog"_s,
        u"gemini-2.0-flash-live-001"_s,
    });
    engineForm->addRow(tr("Gemini Live model:"), geminiModel_);

    geminiVoice_ = new QComboBox(engineBox);
    geminiVoice_->setObjectName(u"liveGeminiVoice"_s);
    for (const QString &voice : {u"Aoede"_s, u"Puck"_s, u"Charon"_s, u"Kore"_s, u"Fenrir"_s}) {
        geminiVoice_->addItem(voice, voice);
    }
    engineForm->addRow(tr("Gemini voice:"), geminiVoice_);

    openaiModel_ = new QComboBox(engineBox);
    openaiModel_->setObjectName(u"liveOpenAiModel"_s);
    openaiModel_->setEditable(true);
    openaiModel_->addItems({
        u"gpt-realtime"_s,
        u"gpt-4o-realtime-preview"_s,
        u"gpt-4o-mini-realtime-preview"_s,
    });
    engineForm->addRow(tr("OpenAI Realtime model:"), openaiModel_);

    openaiVoice_ = new QComboBox(engineBox);
    openaiVoice_->setObjectName(u"liveOpenAiVoice"_s);
    for (const QString &voice : {u"alloy"_s, u"ash"_s, u"ballad"_s, u"coral"_s, u"echo"_s, u"sage"_s, u"shimmer"_s, u"verse"_s}) {
        openaiVoice_->addItem(voice, voice);
    }
    engineForm->addRow(tr("OpenAI voice:"), openaiVoice_);

    engineCol->addLayout(engineForm);

    useNexaVoice_ = new QCheckBox(
        tr("Speak realtime replies using Nexa's own voice (ZipVoice / Piper / Cloud TTS)"), engineBox);
    useNexaVoice_->setObjectName(u"liveUseNexaVoice"_s);
    engineCol->addWidget(useNexaVoice_);

    geminiDetectNote_ = makeNote(
        tr("Auto checks Settings → Providers for a Gemini or OpenAI API key and connects natively over WebSocket; "
           "otherwise (or on disconnect) it seamlessly runs the Universal high-speed engine on your active provider "
           "(agy, opencode, Codex, Claude Code, API, or local)."),
        engineBox);
    engineCol->addWidget(geminiDetectNote_);
    column->addWidget(engineBox);

    // ---- Session & Screen Watching ----
    auto *sessionBox = new QGroupBox(tr("Session && screen watching"), this);
    auto *sessionCol = new QVBoxLayout(sessionBox);
    auto *sessionForm = new QFormLayout;

    defaultMode_ = new QComboBox(sessionBox);
    defaultMode_->setObjectName(u"liveDefaultMode"_s);
    defaultMode_->addItem(tr("Act — Nexa can click, type, drag, and annotate live"), u"act"_s);
    defaultMode_->addItem(tr("Guide — visual overlays and speech only (input tools withheld)"), u"guide"_s);
    sessionForm->addRow(tr("Default mode:"), defaultMode_);

    actionSpeed_ = new QComboBox(sessionBox);
    actionSpeed_->setObjectName(u"liveActionSpeed"_s);
    actionSpeed_->addItem(tr("Deliberate — easy to follow every click visually"), u"deliberate"_s);
    actionSpeed_->addItem(tr("Balanced — crisp and natural (recommended)"), u"balanced"_s);
    actionSpeed_->addItem(tr("Fast — maximum desktop throughput"), u"fast"_s);
    sessionForm->addRow(tr("Action speed:"), actionSpeed_);

    auto *fpsRow = new QHBoxLayout;
    maxFps_ = new QSpinBox(sessionBox);
    maxFps_->setObjectName(u"liveMaxFps"_s);
    maxFps_->setRange(1, 5);
    maxFps_->setSuffix(tr(" fps"));
    fpsRow->addWidget(maxFps_);
    fpsRow->addWidget(new QLabel(tr("maximum adaptive screen frame rate while Live Mode is watching"), sessionBox));
    fpsRow->addStretch();
    sessionForm->addRow(tr("Screen stream cap:"), fpsRow);

    sessionCol->addLayout(sessionForm);

    watchBorderGlow_ = new QCheckBox(
        tr("Show a subtle live-watch border glow around the screen while watching"), sessionBox);
    watchBorderGlow_->setObjectName(u"liveWatchBorderGlow"_s);
    sessionCol->addWidget(watchBorderGlow_);

    parkUserCursor_ = new QCheckBox(
        tr("Keep my physical mouse parked (restore pointer after Nexa clicks while AI cursors stay visible)"),
        sessionBox);
    parkUserCursor_->setObjectName(u"liveParkUserCursor"_s);
    sessionCol->addWidget(parkUserCursor_);

    lowLatencyMode_ = new QCheckBox(
        tr("Low-latency C++ acceleration (diff-first zero-encode skip, fast scaling, 550 ms live VAD, 2 ms local fast path)"),
        sessionBox);
    lowLatencyMode_->setObjectName(u"liveLowLatencyMode"_s);
    sessionCol->addWidget(lowLatencyMode_);
    column->addWidget(sessionBox);

    // ---- Privacy Shield, Smart Safeguards & Mouse Takeover ----
    auto *safetyBox = new QGroupBox(tr("Privacy Shield, safeguards && user takeover"), this);
    auto *safetyCol = new QVBoxLayout(safetyBox);

    privacyShield_ = new QCheckBox(
        tr("Live Privacy Shield (redact password managers, incognito, banking, and .env windows locally in RAM)"),
        safetyBox);
    privacyShield_->setObjectName(u"livePrivacyShield"_s);
    safetyCol->addWidget(privacyShield_);

    auto *blockedForm = new QFormLayout;
    privacyBlockedApps_ = new QLineEdit(safetyBox);
    privacyBlockedApps_->setObjectName(u"livePrivacyBlockedApps"_s);
    privacyBlockedApps_->setPlaceholderText(tr("Extra blocked apps/titles (comma-separated, e.g. Signal, Slack DM, Tax)"));
    blockedForm->addRow(tr("Blocked windows:"), privacyBlockedApps_);
    safetyCol->addLayout(blockedForm);

    smartSafeguards_ = new QCheckBox(
        tr("Smart Live Safeguards (auto-run supervised GUI navigation; confirm risky actions)"),
        safetyBox);
    smartSafeguards_->setObjectName(u"liveSmartSafeguards"_s);
    safetyCol->addWidget(smartSafeguards_);

    auto *safetyNote = makeNote(
        tr("When enabled, routine desktop navigation (clicks, typing, scrolling, dragging, switching apps, and "
           "overlays) runs at full speed while you watch live. Irreversible or sensitive actions — deleting files, "
           "root or destructive shell commands, sending emails/messages/posts, or payment/submit actions — pause "
           "for inline Approve / Deny in the HUD (or saying “approve” / “deny”)."),
        safetyBox);
    safetyCol->addWidget(safetyNote);

    auto *takeoverRow = new QHBoxLayout;
    mouseTakeover_ = new QCheckBox(tr("Auto-pause when I move the mouse more than"), safetyBox);
    mouseTakeover_->setObjectName(u"liveMouseTakeover"_s);
    mouseTakeoverPx_ = new QSpinBox(safetyBox);
    mouseTakeoverPx_->setObjectName(u"liveMouseTakeoverPx"_s);
    mouseTakeoverPx_->setRange(12, 300);
    mouseTakeoverPx_->setSingleStep(4);
    mouseTakeoverPx_->setSuffix(tr(" px"));
    takeoverRow->addWidget(mouseTakeover_);
    takeoverRow->addWidget(mouseTakeoverPx_);
    takeoverRow->addWidget(new QLabel(tr("away from Nexa's pointer"), safetyBox));
    takeoverRow->addStretch();
    safetyCol->addLayout(takeoverRow);

    auto *takeoverNote = makeNote(
        tr("Deliberate physical mouse movement pauses the active Live run and shows [Resume] / [Stop] in the HUD "
           "(suppressed while Hardcore Mode is locked). Press Esc twice within 1 second at any time to stop immediately."),
        safetyBox);
    safetyCol->addWidget(takeoverNote);

    column->addWidget(safetyBox);
    column->addStretch(1);

    connect(engine_, &QComboBox::currentIndexChanged, this, &LiveSettingsPage::updateEnabledStates);
    connect(useNexaVoice_, &QCheckBox::toggled, this, &LiveSettingsPage::updateEnabledStates);
    connect(privacyShield_, &QCheckBox::toggled, this, &LiveSettingsPage::updateEnabledStates);
    connect(mouseTakeover_, &QCheckBox::toggled, this, &LiveSettingsPage::updateEnabledStates);
}

void LiveSettingsPage::load(const LiveConfig &config) {
    const QSignalBlocker b1(engine_);
    const QSignalBlocker b2(geminiModel_);
    const QSignalBlocker b3(geminiVoice_);
    const QSignalBlocker b3b(openaiModel_);
    const QSignalBlocker b3c(openaiVoice_);
    const QSignalBlocker b4(useNexaVoice_);
    const QSignalBlocker b5(defaultMode_);
    const QSignalBlocker b5b(actionSpeed_);
    const QSignalBlocker b6(maxFps_);
    const QSignalBlocker b7(watchBorderGlow_);
    const QSignalBlocker b7b(parkUserCursor_);
    const QSignalBlocker b7c(lowLatencyMode_);
    const QSignalBlocker b7d(privacyShield_);
    const QSignalBlocker b7e(privacyBlockedApps_);
    const QSignalBlocker b8(smartSafeguards_);
    const QSignalBlocker b9(mouseTakeover_);
    const QSignalBlocker b10(mouseTakeoverPx_);

    selectData(engine_, config.engine);

    const QString model = config.geminiModel.trimmed();
    if (!model.isEmpty()) {
        if (geminiModel_->findText(model) < 0) geminiModel_->addItem(model);
        geminiModel_->setCurrentText(model);
    }

    selectData(geminiVoice_, config.geminiVoice);

    const QString oaiModel = config.openaiRealtimeModel.trimmed();
    if (!oaiModel.isEmpty()) {
        if (openaiModel_->findText(oaiModel) < 0) openaiModel_->addItem(oaiModel);
        openaiModel_->setCurrentText(oaiModel);
    }
    selectData(openaiVoice_, config.openaiRealtimeVoice);

    useNexaVoice_->setChecked(config.useNexaVoice);

    selectData(defaultMode_, config.defaultMode);
    selectData(actionSpeed_, config.actionSpeed);
    maxFps_->setValue(std::clamp(config.maxFps, 1, 5));
    watchBorderGlow_->setChecked(config.watchBorderGlow);
    parkUserCursor_->setChecked(config.parkUserCursor);
    lowLatencyMode_->setChecked(config.lowLatencyMode);

    privacyShield_->setChecked(config.privacyShield);
    privacyBlockedApps_->setText(config.privacyBlockedApps.join(u", "_s));
    smartSafeguards_->setChecked(config.smartSafeguards);
    mouseTakeover_->setChecked(config.mouseTakeover);
    mouseTakeoverPx_->setValue(std::clamp(config.mouseTakeoverPx, 12, 300));

    updateEnabledStates();
}

LiveConfig LiveSettingsPage::collect() const {
    LiveConfig out;
    out.engine = engine_->currentData().toString();
    if (out.engine.isEmpty()) out.engine = u"auto"_s;

    const QString model = geminiModel_->currentText().trimmed();
    if (!model.isEmpty()) out.geminiModel = model;

    out.geminiVoice = geminiVoice_->currentData().toString();
    if (out.geminiVoice.isEmpty()) out.geminiVoice = u"Aoede"_s;

    const QString oaiModel = openaiModel_->currentText().trimmed();
    if (!oaiModel.isEmpty()) out.openaiRealtimeModel = oaiModel;

    out.openaiRealtimeVoice = openaiVoice_->currentData().toString();
    if (out.openaiRealtimeVoice.isEmpty()) out.openaiRealtimeVoice = u"alloy"_s;

    out.useNexaVoice = useNexaVoice_->isChecked();
    out.smartSafeguards = smartSafeguards_->isChecked();
    out.mouseTakeover = mouseTakeover_->isChecked();
    out.mouseTakeoverPx = mouseTakeoverPx_->value();
    out.watchBorderGlow = watchBorderGlow_->isChecked();
    out.parkUserCursor = parkUserCursor_->isChecked();
    out.lowLatencyMode = lowLatencyMode_->isChecked();
    out.privacyShield = privacyShield_->isChecked();
    out.privacyBlockedApps = PrivacyShield::parseBlockedAppsText(privacyBlockedApps_->text());
    out.maxFps = maxFps_->value();
    out.defaultMode = defaultMode_->currentData().toString();
    if (out.defaultMode.isEmpty()) out.defaultMode = u"act"_s;
    out.actionSpeed = actionSpeed_->currentData().toString();
    if (out.actionSpeed.isEmpty()) out.actionSpeed = u"balanced"_s;
    return out;
}

void LiveSettingsPage::store(LiveConfig &config) const {
    config = collect();
}

void LiveSettingsPage::setGeminiKeyDetected(bool detected) {
    setRealtimeKeysDetected(detected, false);
}

void LiveSettingsPage::setRealtimeKeysDetected(bool hasGemini, bool hasOpenAi) {
    if (!geminiDetectNote_) return;
    if (hasGemini && hasOpenAi) {
        geminiDetectNote_->setText(
            tr("Both Gemini and OpenAI API keys detected — Auto connects natively to Gemini Live, and you can "
               "switch between Gemini Live, OpenAI Realtime, and your active provider anytime from the HUD."));
    } else if (hasGemini) {
        geminiDetectNote_->setText(
            tr("Gemini API key detected in Settings → Providers — Auto will connect natively to Gemini Live "
               "and fall back to your active provider automatically if disconnected."));
    } else if (hasOpenAi) {
        geminiDetectNote_->setText(
            tr("OpenAI API key detected in Settings → Providers — Auto will connect natively to OpenAI Realtime "
               "and fall back to your active provider automatically if disconnected."));
    } else {
        geminiDetectNote_->setText(
            tr("No Gemini or OpenAI API key detected in Settings → Providers — Auto will use the Universal high-speed "
               "engine on your active Nexa provider. Add a Gemini or OpenAI key anytime for native WebSocket realtime."));
    }
}

void LiveSettingsPage::updateEnabledStates() {
    const QString eng = engine_->currentData().toString();
    const bool universalOnly = eng == u"active-provider"_s;
    const bool geminiActive = !universalOnly && eng != u"openai-realtime"_s;
    const bool openaiActive = !universalOnly && eng != u"gemini-live"_s;
    geminiModel_->setEnabled(geminiActive);
    openaiModel_->setEnabled(openaiActive);
    useNexaVoice_->setEnabled(!universalOnly);
    geminiVoice_->setEnabled(geminiActive && !useNexaVoice_->isChecked());
    openaiVoice_->setEnabled(openaiActive && !useNexaVoice_->isChecked());
    privacyBlockedApps_->setEnabled(privacyShield_->isChecked());
    mouseTakeoverPx_->setEnabled(mouseTakeover_->isChecked());
}

} // namespace nexa
