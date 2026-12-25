#pragma once

#include "core/tools/ToolSpec.h"

#include <QJsonObject>
#include <QString>

#include <functional>

namespace nexa {

enum class PolicyMode {
    Autonomous,             // run everything; risky actions are only flagged in the audit log
    ConfirmRisky,           // ask before root and destructive actions
    ConfirmAll,             // ask before every action that changes something
};

struct PolicyDecision {
    bool needsConfirmation{false};
    bool destructive{false};
    QString reason;         // why it is risky (empty when it is not)
};

// Strategy for "may this action run unattended?". Pure: no I/O.
class PolicyEngine {
public:
    using LiveClassifier = std::function<PolicyDecision(const ToolSpec &spec, const QJsonObject &arguments)>;

    explicit PolicyEngine(PolicyMode mode = PolicyMode::Autonomous) : mode_(mode) {}

    PolicyMode mode() const { return mode_; }
    void setMode(PolicyMode mode) { mode_ = mode; }

    // Smart Live Safeguards: active while Nexa Live is running and live.smartSafeguards is enabled.
    // Auto-runs supervised GUI navigation at full speed while confirming destructive/root/sensitive actions.
    bool liveSafeguardsActive() const { return liveSafeguardsActive_; }
    void setLiveSafeguards(bool active) { liveSafeguardsActive_ = active; }
    void setLiveClassifier(LiveClassifier classifier) { liveClassifier_ = std::move(classifier); }

    PolicyDecision evaluate(const ToolSpec &spec, const QJsonObject &arguments,
                            const QString &source = {}) const;

    // Safe-Unattended Policy for scheduled/proactive background jobs: auto-runs read-only and safe
    // local tools while holding destructive, root/privileged, input-injection, or sensitive actions
    // for explicit Desktop or Phone approval.
    static bool isUnattendedSource(const QString &source);

    // Returns why a shell command is destructive (rm -r, mkfs, dd of=, shutdown, …), or an empty string.
    static QString destructiveReason(const QString &command);

    static PolicyMode modeFromString(const QString &value);
    static QString modeToString(PolicyMode mode);

private:
    PolicyMode mode_;
    bool liveSafeguardsActive_{false};
    LiveClassifier liveClassifier_;
};

} // namespace nexa
