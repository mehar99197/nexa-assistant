#pragma once

#include "core/config/Config.h"

#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QSpinBox;

namespace nexa {

// Settings → Live Mode (View / Form widget matching MissionSettingsPage): configures the dual-engine
// routing (Auto / Gemini Live / Active Nexa provider), Gemini Live model & voice, Smart Live
// Safeguards, Mouse Takeover pause threshold, watch border glow, adaptive FPS cap, and default mode.
class LiveSettingsPage : public QWidget {
    Q_OBJECT
public:
    explicit LiveSettingsPage(QWidget *parent = nullptr);
    LiveSettingsPage(const LiveConfig &config, QWidget *parent = nullptr);

    void load(const LiveConfig &config);
    LiveConfig collect() const;
    void store(LiveConfig &config) const;

    // Optional live-status hint for SettingsDialog showing which native realtime engines are ready.
    void setGeminiKeyDetected(bool detected);
    void setRealtimeKeysDetected(bool hasGemini, bool hasOpenAi);

private:
    void buildUi();
    void updateEnabledStates();

    QComboBox *engine_{nullptr};
    QLabel *geminiDetectNote_{nullptr};
    QComboBox *geminiModel_{nullptr};
    QComboBox *geminiVoice_{nullptr};
    QComboBox *openaiModel_{nullptr};
    QComboBox *openaiVoice_{nullptr};
    QCheckBox *useNexaVoice_{nullptr};

    QComboBox *defaultMode_{nullptr};
    QComboBox *actionSpeed_{nullptr};
    QSpinBox *maxFps_{nullptr};
    QCheckBox *watchBorderGlow_{nullptr};
    QCheckBox *parkUserCursor_{nullptr};
    QCheckBox *lowLatencyMode_{nullptr};

    QCheckBox *privacyShield_{nullptr};
    QLineEdit *privacyBlockedApps_{nullptr};
    QCheckBox *smartSafeguards_{nullptr};
    QCheckBox *mouseTakeover_{nullptr};
    QSpinBox *mouseTakeoverPx_{nullptr};
};

} // namespace nexa
