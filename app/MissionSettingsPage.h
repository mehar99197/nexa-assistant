#pragma once

#include "core/config/Config.h"

#include <QWidget>

class QCheckBox;
class QSpinBox;

namespace nexa {

// Settings → Mission: how many tasks run at once (the rest wait in the queue), agent completion/recovery limits for
// smaller models, and which provider and model each kind of agent works with — Auto by default, which gives code to a
// coding program and the screen and the phone to a provider that sees.
class MissionSettingsPage : public QWidget {
    Q_OBJECT
public:
    MissionSettingsPage(const Config &config, QWidget *parent = nullptr);

    void store(MissionConfig &mission) const;
    void store(MissionConfig &mission, AgentConfig &agent) const;

private:
    QSpinBox *slots_{nullptr};
    QSpinBox *maxToolRounds_{nullptr};
    QCheckBox *autoContinue_{nullptr};
    QSpinBox *maxContinuations_{nullptr};
};

} // namespace nexa
