#pragma once

#include "core/Result.h"

#include <QJsonObject>
#include <QList>
#include <QPoint>
#include <QString>

#include <functional>

namespace nexa {

class IScreenStream;
class IScreenReader;
class IInputBackend;
class MouseTakeoverGuard;
class ToolRegistry;

// One target point inside an op="multi_click" rapid burst.
struct ClickTarget {
    int x{0};
    int y{0};
    QString label;
    int button{1};
    int count{1};

    bool operator==(const ClickTarget &) const = default;
};

// One validated GUI step inside a `screen_act` action batch.
struct ActionStep {
    QString op; // move | click | double_click | right_click | multi_click | drag | hover | type | paste | key | scroll | wait | wait_stable | zoom
    int x{0}, y{0}, toX{0}, toY{0};
    int w{0}, h{0};
    int dx{0}, dy{0};
    QString text;
    QString keys;
    QString label;
    QList<ClickTarget> targets;
    int ms{0};
    int button{1};
    int count{1};

    bool operator==(const ActionStep &) const = default;
};

// Pure parser and strict bounds validator for `screen_act` arguments (1..20 steps).
Result<QList<ActionStep>> parseActionBatch(const QJsonObject &arguments);

struct FastActionDeps {
    std::function<IInputBackend *()> input;
    IScreenStream *screenStream{nullptr};
    IScreenReader *screenReader{nullptr};
    MouseTakeoverGuard *takeoverGuard{nullptr};
    std::function<bool()> allowed;
    std::function<void(QPoint screenPos, const QString &kind)> onVisualFeedback; // click ripple / drag trail
    // Projects multiple simultaneous numbered AI virtual cursors on the overlay (1-based index).
    std::function<void(int index, QPoint screenPos, const QString &label)> onMultiCursor;
    std::function<QString()> actionSpeed; // deliberate | balanced | fast (optional; defaults to fast/0ms in tests)
    // When true, saves the user's physical pointer before a pointer-moving batch and restores it afterward
    // (Skydive-style parked user cursor while AI virtual cursors remain visible on clicked targets).
    std::function<bool()> parkUserCursor;
    // Optional telemetry hook reporting total batch execution ms, post-action settle ms, and visual diff score.
    std::function<void(qint64 actionMs, qint64 settleMs, double visualChangeScore)> onBatchMetrics;
};

// Registers `screen_act` (batched high-speed GUI actions with optional post-action ScreenFrame
// JPEG and compact accessibility outline in a single ToolResult).
void registerFastActionTools(ToolRegistry &registry, FastActionDeps deps);

} // namespace nexa
