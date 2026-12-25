#include "core/mission/DelegateTool.h"

#include "core/mission/AgentRole.h"
#include "core/mission/MissionControl.h"
#include "core/tools/ToolArguments.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

QJsonArray extractArrayArg(const QJsonObject &arguments, const QString &key) {
    const QJsonValue val = arguments.value(key);
    if (val.isArray()) return val.toArray();
    if (val.isString()) {
        const QJsonDocument doc = QJsonDocument::fromJson(val.toString().trimmed().toUtf8());
        if (doc.isArray()) return doc.array();
    }
    return {};
}

} // namespace

DelegateTool::DelegateTool(MissionControl *mission)
    : mission_(mission),
      spec_{QString(kName),
            u"Hand a self-contained part of your task to another of Nexa's agents and get its final answer back. Each "
            "role works with the model that fits it: web (the browser: sites, forms, mail), code (programs, scripts, "
            "tests), screen (what is on the PC's screen), phone (the user's Android phone), general (anything else). "
            "It does not see this conversation: say in `task` everything it needs, and use it only for work another "
            "role does better or that can go on alongside yours."_s,
            schema::object({{u"role"_s, schema::choice(u"Which agent does it"_s,
                                                       {u"web"_s, u"code"_s, u"screen"_s, u"phone"_s, u"general"_s})},
                            {u"task"_s, schema::string(u"What to do, complete in itself"_s)},
                            {u"context"_s, schema::string(u"What it needs to know from your task (optional)"_s)}},
                           {u"role"_s, u"task"_s}),
            false} {}

void DelegateTool::invoke(const QJsonObject &arguments, Done done) {
    invokeFor(arguments, ToolContext{}, std::move(done));
}

void DelegateTool::invokeFor(const QJsonObject &arguments, const ToolContext &context, Done done) {
    if (context.task == 0) {
        done(Error{ErrorCode::NotSupported, u"delegate_task works only inside a task on the mission board"_s});
        return;
    }
    const Result<QString> roleKeyText = toolargs::requiredString(arguments, u"role"_s);
    const std::optional<AgentRole> role = roleKeyText ? roleFromKey(roleKeyText.value()) : std::nullopt;
    if (!role) {
        done(Error{ErrorCode::InvalidArgument, u"role must be one of web, code, screen, phone, general"_s});
        return;
    }
    const Result<QString> task = toolargs::requiredString(arguments, u"task"_s);
    if (!task) {
        done(task.error());
        return;
    }
    mission_->delegate(context.task, *role, task.value(), arguments.value(u"context"_s).toString().trimmed(),
                       std::move(done));
}

DelegateParallelTool::DelegateParallelTool(MissionControl *mission)
    : mission_(mission),
      spec_{QString(kName),
            u"Fan out multiple independent sub-tasks in parallel across Nexa's Mission Control slots and get all "
            "their aggregated answers back in order once they finish. Each item specifies `role` (web, code, screen, "
            "phone, general), `task` (complete instructions), and optional `context`."_s,
            schema::object(
                {{u"tasks"_s,
                  schema::array(
                      u"List of 1 to 8 independent sub-tasks to run concurrently"_s,
                      schema::object(
                          {{u"role"_s, schema::choice(u"Which agent role executes this sub-task"_s,
                                                      {u"web"_s, u"code"_s, u"screen"_s, u"phone"_s, u"general"_s})},
                           {u"task"_s, schema::string(u"Self-contained instructions for this sub-agent"_s)},
                           {u"context"_s, schema::string(u"Background facts from the parent task (optional)"_s)}},
                          {u"role"_s, u"task"_s}))}},
                {u"tasks"_s}),
            false} {}

void DelegateParallelTool::invoke(const QJsonObject &arguments, Done done) {
    invokeFor(arguments, ToolContext{}, std::move(done));
}

void DelegateParallelTool::invokeFor(const QJsonObject &arguments, const ToolContext &context, Done done) {
    if (context.task == 0) {
        done(Error{ErrorCode::NotSupported, u"delegate_parallel works only inside a task on the mission board"_s});
        return;
    }
    const QJsonArray rawTasks = extractArrayArg(arguments, u"tasks"_s);
    if (rawTasks.isEmpty()) {
        done(Error{ErrorCode::InvalidArgument, u"tasks must be a non-empty array of {role, task} objects"_s});
        return;
    }
    if (rawTasks.size() > kMaxSubTasks) {
        done(Error{ErrorCode::InvalidArgument,
                   u"delegate_parallel takes at most %1 sub-tasks at once"_s.arg(kMaxSubTasks)});
        return;
    }
    QList<DelegatedSubTask> parsed;
    parsed.reserve(rawTasks.size());
    for (int i = 0; i < rawTasks.size(); ++i) {
        if (!rawTasks.at(i).isObject()) {
            done(Error{ErrorCode::InvalidArgument, u"tasks[%1] must be an object"_s.arg(i)});
            return;
        }
        const QJsonObject item = rawTasks.at(i).toObject();
        const std::optional<AgentRole> role = roleFromKey(item.value(u"role"_s).toString().trimmed().toLower());
        if (!role) {
            done(Error{ErrorCode::InvalidArgument,
                       u"tasks[%1].role must be one of web, code, screen, phone, general"_s.arg(i)});
            return;
        }
        const QString subTaskText = item.value(u"task"_s).toString().trimmed();
        if (subTaskText.isEmpty()) {
            done(Error{ErrorCode::InvalidArgument, u"tasks[%1].task must not be empty"_s.arg(i)});
            return;
        }
        parsed.append(DelegatedSubTask{
            .role = *role,
            .task = subTaskText,
            .context = item.value(u"context"_s).toString().trimmed(),
        });
    }
    mission_->delegateParallel(context.task, parsed, std::move(done));
}

TaskChecklistTool::TaskChecklistTool(MissionControl *mission)
    : mission_(mission),
      spec_{QString(kName),
            u"Publish or update a live step-by-step checklist for a multi-step task so the user can track progress "
            "live on Mission Control, the chat window, and their phone. Call it at the start of multi-step work and "
            "update step statuses as each step finishes."_s,
            schema::object(
                {{u"steps"_s,
                  schema::array(
                      u"Ordered list of task steps and their current status"_s,
                      schema::object(
                          {{u"title"_s, schema::string(u"Short description of the step"_s)},
                           {u"status"_s, schema::choice(u"Current status of the step"_s,
                                                        {u"pending"_s, u"in_progress"_s, u"done"_s, u"skipped"_s})}},
                          {u"title"_s, u"status"_s}))}},
                {u"steps"_s}),
            false} {}

void TaskChecklistTool::invoke(const QJsonObject &arguments, Done done) {
    invokeFor(arguments, ToolContext{}, std::move(done));
}

void TaskChecklistTool::invokeFor(const QJsonObject &arguments, const ToolContext &context, Done done) {
    if (context.task == 0) {
        done(Error{ErrorCode::NotSupported, u"task_checklist works only inside a task on the mission board"_s});
        return;
    }
    const QJsonArray rawSteps = extractArrayArg(arguments, u"steps"_s);
    if (rawSteps.isEmpty()) {
        done(Error{ErrorCode::InvalidArgument, u"steps must be a non-empty array of {title, status} objects"_s});
        return;
    }
    if (rawSteps.size() > kMaxSteps) {
        done(Error{ErrorCode::InvalidArgument, u"task_checklist takes at most %1 steps"_s.arg(kMaxSteps)});
        return;
    }
    QList<TaskStepItem> steps;
    steps.reserve(rawSteps.size());
    for (int i = 0; i < rawSteps.size(); ++i) {
        if (!rawSteps.at(i).isObject()) {
            done(Error{ErrorCode::InvalidArgument, u"steps[%1] must be an object"_s.arg(i)});
            return;
        }
        const QJsonObject obj = rawSteps.at(i).toObject();
        const QString title = obj.value(u"title"_s).toString().simplified();
        if (title.isEmpty()) {
            done(Error{ErrorCode::InvalidArgument, u"steps[%1].title must not be empty"_s.arg(i)});
            return;
        }
        QString status = obj.value(u"status"_s).toString().trimmed().toLower();
        if (status != u"pending"_s && status != u"in_progress"_s && status != u"done"_s && status != u"skipped"_s) {
            status = u"pending"_s;
        }
        steps.append(TaskStepItem{.title = title, .status = status});
    }
    const Result<QString> updated = mission_->updateChecklist(context.task, steps);
    if (!updated) {
        done(updated.error());
        return;
    }
    done(toolargs::text(updated.value()));
}

} // namespace nexa
