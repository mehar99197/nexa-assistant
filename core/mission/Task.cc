#include "core/mission/Task.h"

#include <algorithm>
#include <cmath>

using namespace Qt::StringLiterals;

namespace nexa {

QString taskStateName(TaskState state) {
    switch (state) {
    case TaskState::Queued: return u"QUEUED"_s;
    case TaskState::Running: return u"RUNNING"_s;
    case TaskState::AwaitingYou: return u"AWAITING YOU"_s;
    case TaskState::Delegating: return u"DELEGATING"_s;
    case TaskState::Paused: return u"PAUSED"_s;
    case TaskState::Done: return u"DONE"_s;
    case TaskState::Failed: return u"FAILED"_s;
    case TaskState::Stopped: return u"STOPPED"_s;
    }
    return u"QUEUED"_s;
}

bool holdsSlot(TaskState state) {
    return state == TaskState::Running || state == TaskState::AwaitingYou;
}

bool isFinished(TaskState state) {
    return state == TaskState::Done || state == TaskState::Failed || state == TaskState::Stopped;
}

QString markedForModel(const QString &text, const QString &source) {
    return (source == u"voice"_s || source == u"phone-voice"_s || source == u"live-voice"_s
            || source == u"live-guide-handoff"_s)
               ? u"[voice] "_s + text
               : text;
}

QString titleFor(const QString &text) {
    constexpr qsizetype kMax = 80;
    QString line;
    for (const QString &candidate : text.split(u'\n')) {
        line = candidate.simplified();
        if (!line.isEmpty()) break;
    }
    if (line.size() > kMax) line = line.left(kMax - 1) + u"…"_s;
    return line;
}

int estimateProgress(int steps, int toolCalls, TaskState state) {
    if (state == TaskState::Done) return 100;
    if (state == TaskState::Queued) return 0;
    // Quick at first, slower as the work drags on: 100 − 90·0.85^work, so it never reaches 100 while it runs.
    const double work = std::max(0, steps) + 0.5 * std::max(0, toolCalls);
    double progress = 100.0 - 90.0 * std::pow(0.85, work);
    return std::clamp(int(progress), 5, 97);
}

int checklistProgress(const QList<TaskStepItem> &checklist, TaskState state) {
    if (state == TaskState::Done) return 100;
    if (checklist.isEmpty()) return -1;
    double completed = 0.0;
    for (const TaskStepItem &item : checklist) {
        if (item.status == u"done"_s || item.status == u"skipped"_s) {
            completed += 1.0;
        } else if (item.status == u"in_progress"_s) {
            completed += 0.5;
        }
    }
    const int pct = int(std::lround((100.0 * completed) / double(checklist.size())));
    return state == TaskState::Queued ? 0 : std::clamp(pct, 5, 99);
}

QString checklistSubStatus(const QList<TaskStepItem> &checklist) {
    if (checklist.isEmpty()) return {};
    int doneCount = 0;
    for (qsizetype i = 0; i < checklist.size(); ++i) {
        const TaskStepItem &item = checklist.at(i);
        if (item.status == u"done"_s || item.status == u"skipped"_s) {
            ++doneCount;
        } else if (item.status == u"in_progress"_s) {
            return u"[%1/%2] %3"_s.arg(i + 1).arg(checklist.size()).arg(item.title);
        }
    }
    return u"[%1/%2 steps done]"_s.arg(doneCount).arg(checklist.size());
}

QString formatChecklistLines(const QList<TaskStepItem> &checklist) {
    QStringList lines;
    lines.reserve(checklist.size());
    for (qsizetype i = 0; i < checklist.size(); ++i) {
        const TaskStepItem &item = checklist.at(i);
        const QString glyph = item.status == u"done"_s        ? u"✓"_s
                            : item.status == u"in_progress"_s ? u"●"_s
                            : item.status == u"skipped"_s     ? u"–"_s
                                                              : u"○"_s;
        lines.append(u"%1 %2. %3"_s.arg(glyph).arg(i + 1).arg(item.title));
    }
    return lines.join(u'\n');
}

} // namespace nexa
