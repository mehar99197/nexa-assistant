#pragma once

#include "core/mission/AgentRole.h"
#include "core/tools/ITool.h"

#include <QJsonObject>
#include <QList>
#include <QString>

namespace nexa {

class MissionControl;

struct DelegatedSubTask {
    AgentRole role{AgentRole::General};
    QString task;
    QString context;
};

// delegate_task (Command): a lead agent hands a self-contained part of its task to an agent of another role, which
// works on it with the model that fits that role, and gets its final answer back as the result. Only inside a task,
// one level deep (a sub-task's agent is not offered it). Not mutating itself: what the sub-task does is checked and
// audited action by action. Its cancel() is a no-op: stopping a task stops its sub-tasks (MissionControl).
class DelegateTool : public ITool {
public:
    explicit DelegateTool(MissionControl *mission);

    const ToolSpec &spec() const override { return spec_; }
    void invoke(const QJsonObject &arguments, Done done) override;
    void invokeFor(const QJsonObject &arguments, const ToolContext &context, Done done) override;

    static constexpr QLatin1StringView kName{"delegate_task"};

private:
    MissionControl *mission_;
    ToolSpec spec_;
};

// delegate_parallel (Command): multi-agent fan-out across Mission Control slots. Spawns 1..8 sub-agents concurrently
// (up to maxConcurrent active at once, queuing overflow slots cleanly) and returns their aggregated answers in exact
// request order once all sub-tasks complete.
class DelegateParallelTool : public ITool {
public:
    static constexpr int kMaxSubTasks = 8;
    static constexpr QLatin1StringView kName{"delegate_parallel"};

    explicit DelegateParallelTool(MissionControl *mission);

    const ToolSpec &spec() const override { return spec_; }
    void invoke(const QJsonObject &arguments, Done done) override;
    void invokeFor(const QJsonObject &arguments, const ToolContext &context, Done done) override;

private:
    MissionControl *mission_;
    ToolSpec spec_;
};

// task_checklist (Command): live step/checklist progress tracking for a Mission Control task. Lets the agent publish
// and update its step-by-step plan (pending / in_progress / done / skipped) so Mission Control, Chat, and Phone show
// accurate live step progress.
class TaskChecklistTool : public ITool {
public:
    static constexpr int kMaxSteps = 24;
    static constexpr QLatin1StringView kName{"task_checklist"};

    explicit TaskChecklistTool(MissionControl *mission);

    const ToolSpec &spec() const override { return spec_; }
    void invoke(const QJsonObject &arguments, Done done) override;
    void invokeFor(const QJsonObject &arguments, const ToolContext &context, Done done) override;

private:
    MissionControl *mission_;
    ToolSpec spec_;
};

} // namespace nexa
