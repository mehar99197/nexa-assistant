#pragma once

#include "core/tools/ToolSpec.h"

#include <QJsonObject>
#include <QString>

namespace nexa {

struct LiveSafetyAssessment {
    bool allowedWithoutPrompt{false};
    bool sensitive{false};
    QString reason;
};

// Pure policy classifier for Smart Live Safeguards mode: permits supervised local GUI navigation
// without interruption while gating irreversible, destructive, elevated, or external-communication
// actions behind an inline HUD approval prompt.
class LiveSafety {
public:
    static LiveSafetyAssessment classify(const ToolSpec &spec, const QJsonObject &arguments);
    static bool isGuiNavigationTool(const QString &toolName);
    static bool looksSensitiveTextOrAction(const QString &toolName, const QJsonObject &arguments,
                                           QString *reasonOut = nullptr);
};

} // namespace nexa
