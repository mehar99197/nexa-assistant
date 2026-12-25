#include "core/proactive/ProactiveTools.h"

#include "core/proactive/ProactiveEngine.h"
#include "core/tools/FunctionTool.h"
#include "core/tools/ToolArguments.h"
#include "core/tools/ToolRegistry.h"

#include <QDateTime>
#include <QPointer>

using namespace Qt::StringLiterals;

namespace nexa {

void registerProactiveTools(ToolRegistry &registry, ProactiveEngine *engine) {
    if (!engine) return;
    const QPointer<ProactiveEngine> pro(engine);

    ToolSpec setTimerSpec{
        u"set_timer"_s,
        u"Start a countdown timer that alerts the user (voice, desktop tray, chat, and paired phone) when time is up."_s,
        schema::object(
            {{u"duration_seconds"_s, schema::integer(u"Duration in seconds (e.g. 300 for 5 minutes)"_s, 1, 30 * 24 * 3600)},
             {u"duration"_s, schema::string(u"Human duration string, e.g. \"5m\", \"1h 30m\", \"45s\" (used when duration_seconds is omitted)"_s)},
             {u"label"_s, schema::string(u"Optional label, e.g. \"Tea\" or \"Pomodoro\""_s)}},
            {})};
    registry.add(FunctionTool::sync(setTimerSpec, [pro](const QJsonObject &args) -> Result<ToolResult> {
        if (!pro) return Error{ErrorCode::NotSupported, u"Proactive engine is unavailable."_s};
        int seconds = toolargs::intArg(args, u"duration_seconds"_s).value_or(0);
        if (seconds <= 0) {
            const QString rawDur = args.value(u"duration"_s).toString().trimmed();
            if (rawDur.isEmpty()) {
                return Error{ErrorCode::InvalidArgument, u"Provide `duration_seconds` or `duration` (e.g. \"5m\")."_s};
            }
            const Result<int> parsed = ProactiveEngine::parseDurationSeconds(rawDur);
            if (!parsed) return parsed.error();
            seconds = parsed.value();
        }
        const Result<ProactiveItem> created = pro->addTimer(seconds, args.value(u"label"_s).toString());
        if (!created) return created.error();
        return toolargs::text(u"Started timer [%1] \"%2\" for %3."_s.arg(
            created.value().id, created.value().label, ProactiveEngine::formatDuration(seconds)));
    }));

    ToolSpec cancelTimerSpec{
        u"cancel_timer"_s,
        u"Cancel an active countdown timer by id or label, or pass \"all\" to cancel every running timer."_s,
        schema::object({{u"target"_s, schema::string(u"Timer id, label, or \"all\" (omit when only one timer is running)"_s)}})};
    registry.add(FunctionTool::sync(cancelTimerSpec, [pro](const QJsonObject &args) -> Result<ToolResult> {
        if (!pro) return Error{ErrorCode::NotSupported, u"Proactive engine is unavailable."_s};
        QString target = args.value(u"target"_s).toString().trimmed();
        if (target.isEmpty()) target = args.value(u"id"_s).toString().trimmed();
        if (target.isEmpty()) target = args.value(u"label"_s).toString().trimmed();
        const Result<int> cancelled = pro->cancelTimer(target);
        if (!cancelled) return cancelled.error();
        return toolargs::text(u"Cancelled %1 timer%2."_s.arg(cancelled.value())
                                  .arg(cancelled.value() == 1 ? QString() : u"s"_s));
    }));

    ToolSpec reminderSpec{
        u"add_reminder"_s,
        u"Create a persistent reminder at a specific time or after a delay (survives restarts). Can notify the user "
        "or trigger an unattended prompt/skill under Nexa's Safe-Unattended Policy."_s,
        schema::object(
            {{u"text"_s, schema::string(u"What to remind the user about"_s)},
             {u"when"_s, schema::string(u"When to trigger: e.g. \"in 20m\", \"17:30\", \"tomorrow 09:00\", or ISO \"2026-12-23T15:00\""_s)},
             {u"in_seconds"_s, schema::integer(u"Alternative relative delay in seconds"_s, 1, 365 * 24 * 3600)},
             {u"action"_s, schema::choice(u"What happens when due (default: notify)"_s, {u"notify"_s, u"prompt"_s, u"skill"_s})},
             {u"payload"_s, schema::string(u"Optional prompt text or skill name when action is prompt or skill"_s)}},
            {u"text"_s})};
    registry.add(FunctionTool::sync(reminderSpec, [pro](const QJsonObject &args) -> Result<ToolResult> {
        if (!pro) return Error{ErrorCode::NotSupported, u"Proactive engine is unavailable."_s};
        const Result<QString> text = toolargs::requiredString(args, u"text"_s);
        if (!text) return text.error();
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        qint64 dueMs = 0;
        if (const auto inSec = toolargs::intArg(args, u"in_seconds"_s); inSec && *inSec > 0) {
            dueMs = now + qint64(*inSec) * 1'000;
        } else {
            const QString when = args.value(u"when"_s).toString().trimmed();
            if (when.isEmpty()) {
                return Error{ErrorCode::InvalidArgument, u"Provide `when` (e.g. \"17:30\" or \"in 20m\") or `in_seconds`."_s};
            }
            const Result<qint64> parsed = ProactiveEngine::parseWhenMs(when, now);
            if (!parsed) return parsed.error();
            dueMs = parsed.value();
        }
        const ProactiveAction act = proactiveActionFromKey(args.value(u"action"_s).toString(u"notify"_s));
        const Result<ProactiveItem> item =
            pro->addReminder(dueMs, text.value(), act, args.value(u"payload"_s).toString());
        if (!item) return item.error();
        const QString dueStr = QDateTime::fromMSecsSinceEpoch(item.value().dueAtMs).toString(u"yyyy-MM-dd HH:mm"_s);
        return toolargs::text(u"Saved reminder [%1] \"%2\" for %3."_s.arg(item.value().id, item.value().label, dueStr));
    }));

    ToolSpec routineSpec{
        u"add_routine"_s,
        u"Schedule a persistent recurring daily or 5-field cron routine (e.g. \"09:00\", \"30 9 * * 1-5\", \"*/30 * * * *\"). "
        "Can alert the user (`notify`), run an unattended AI prompt (`prompt`), or invoke a skill (`skill`). "
        "Missed intervals while the PC is off or asleep run at most once on wake."_s,
        schema::object(
            {{u"schedule"_s, schema::string(u"Daily \"HH:MM\" (e.g. \"09:00\"), \"every 30m\", or 5-field cron \"min hour dom month dow\""_s)},
             {u"label"_s, schema::string(u"Short title for the routine"_s)},
             {u"action"_s, schema::choice(u"Action kind (default: notify)"_s, {u"notify"_s, u"prompt"_s, u"skill"_s})},
             {u"payload"_s, schema::string(u"Notification message, AI prompt to execute, or skill name"_s)}},
            {u"schedule"_s, u"label"_s})};
    registry.add(FunctionTool::sync(routineSpec, [pro](const QJsonObject &args) -> Result<ToolResult> {
        if (!pro) return Error{ErrorCode::NotSupported, u"Proactive engine is unavailable."_s};
        const Result<QString> schedule = toolargs::requiredString(args, u"schedule"_s);
        if (!schedule) return schedule.error();
        const Result<QString> label = toolargs::requiredString(args, u"label"_s);
        if (!label) return label.error();
        const ProactiveAction act = proactiveActionFromKey(args.value(u"action"_s).toString(u"notify"_s));
        const Result<ProactiveItem> item =
            pro->addRoutine(schedule.value(), label.value(), act, args.value(u"payload"_s).toString());
        if (!item) return item.error();
        const QString nextStr = QDateTime::fromMSecsSinceEpoch(item.value().dueAtMs).toString(u"yyyy-MM-dd HH:mm"_s);
        return toolargs::text(u"Scheduled routine [%1] \"%2\" (%3) — next run %4."_s.arg(
            item.value().id, item.value().label, item.value().schedule, nextStr));
    }));

    ToolSpec watcherSpec{
        u"add_watcher"_s,
        u"Monitor a background condition (`process`, `build`, `battery`, or `url`) and alert or trigger a prompt/skill "
        "when it fires."_s,
        schema::object(
            {{u"kind"_s, schema::choice(u"What to watch"_s, {u"process"_s, u"build"_s, u"battery"_s, u"url"_s})},
             {u"target"_s, schema::string(u"Process name/PID, build process/artifact path (default \"auto\"), or HTTP(S) URL"_s)},
             {u"condition"_s, schema::choice(u"Trigger condition"_s,
                                             {u"exit"_s, u"running"_s, u"below"_s, u"above"_s, u"up"_s, u"down"_s, u"changed"_s})},
             {u"threshold"_s, schema::integer(u"Battery percentage threshold (default 20)"_s, 1, 100)},
             {u"label"_s, schema::string(u"Optional human label"_s)},
             {u"action"_s, schema::choice(u"Action when triggered (default: notify)"_s, {u"notify"_s, u"prompt"_s, u"skill"_s})},
             {u"payload"_s, schema::string(u"Optional alert message, AI prompt, or skill name"_s)},
             {u"repeat"_s, schema::boolean(u"Keep watching after firing once (default false)"_s)}},
            {u"kind"_s})};
    registry.add(FunctionTool::sync(watcherSpec, [pro](const QJsonObject &args) -> Result<ToolResult> {
        if (!pro) return Error{ErrorCode::NotSupported, u"Proactive engine is unavailable."_s};
        const Result<QString> kind = toolargs::requiredString(args, u"kind"_s);
        if (!kind) return kind.error();
        ProactiveEngine::WatcherSpec spec;
        spec.watcherKind = kind.value();
        spec.target = args.value(u"target"_s).toString();
        spec.condition = args.value(u"condition"_s).toString();
        spec.threshold = toolargs::intArg(args, u"threshold"_s).value_or(20);
        spec.label = args.value(u"label"_s).toString();
        spec.action = proactiveActionFromKey(args.value(u"action"_s).toString(u"notify"_s));
        spec.payload = args.value(u"payload"_s).toString();
        spec.repeat = toolargs::boolArg(args, u"repeat"_s).value_or(false);
        const Result<ProactiveItem> created = pro->addWatcher(spec);
        if (!created) return created.error();
        return toolargs::text(u"Added watcher [%1] %2."_s.arg(created.value().id, created.value().label));
    }));

    ToolSpec listSpec{
        u"list_proactive"_s,
        u"List all active countdown timers, scheduled reminders, recurring cron/daily routines, and background watchers."_s,
        schema::object()};
    listSpec.mutating = false;
    registry.add(FunctionTool::sync(listSpec, [pro](const QJsonObject &) -> Result<ToolResult> {
        if (!pro) return Error{ErrorCode::NotSupported, u"Proactive engine is unavailable."_s};
        return toolargs::text(pro->formatSummary());
    }));

    ToolSpec removeSpec{
        u"remove_proactive"_s,
        u"Remove a timer, reminder, routine, or background watcher by its id or label."_s,
        schema::object({{u"target"_s, schema::string(u"Item id (e.g. \"r4a2b\") or label"_s)}}, {u"target"_s})};
    registry.add(FunctionTool::sync(removeSpec, [pro](const QJsonObject &args) -> Result<ToolResult> {
        if (!pro) return Error{ErrorCode::NotSupported, u"Proactive engine is unavailable."_s};
        const Result<QString> target = toolargs::requiredString(args, u"target"_s);
        if (!target) return target.error();
        const Result<ProactiveItem> removed = pro->removeItem(target.value());
        if (!removed) return removed.error();
        return toolargs::text(u"Removed %1 [%2] \"%3\"."_s.arg(
            proactiveKindKey(removed.value().kind), removed.value().id, removed.value().label));
    }));
}

} // namespace nexa
