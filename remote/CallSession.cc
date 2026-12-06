#include "remote/CallSession.h"

#include <QRegularExpression>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

QString compactLine(const QString &text, int maxLen = 140) {
    QString out = text.simplified();
    if (out.size() > maxLen) out = out.left(maxLen - 1).trimmed() + u"…"_s;
    return out;
}

} // namespace

void CallSession::begin(const QString &callId, const QDateTime &now) {
    callId_ = callId;
    startedAt_ = now.isValid() ? now : QDateTime::currentDateTimeUtc();
    turns_.clear();
    tasks_.clear();
}

void CallSession::clear() {
    callId_.clear();
    startedAt_ = {};
    turns_.clear();
    tasks_.clear();
}

int CallSession::durationSeconds(const QDateTime &now) const {
    if (!startedAt_.isValid()) return 0;
    const QDateTime ref = now.isValid() ? now : QDateTime::currentDateTimeUtc();
    return int(std::max<qint64>(0, startedAt_.secsTo(ref)));
}

void CallSession::addTurn(const QString &speaker, const QString &text, bool isWorkTask, const QDateTime &now) {
    const QString cleaned = text.trimmed();
    if (cleaned.isEmpty()) return;
    turns_.append(Turn{speaker, cleaned, now.isValid() ? now : QDateTime::currentDateTimeUtc(), isWorkTask});
}

void CallSession::trackTask(quint64 id, const QString &title) {
    if (id == 0) return;
    for (SideTask &t : tasks_) {
        if (t.id == id) return;
    }
    tasks_.append(SideTask{id, shortTitle(title), u"running"_s, {}});
}

const CallSession::SideTask *CallSession::updateTask(quint64 id, const QString &status, const QString &detail) {
    for (SideTask &t : tasks_) {
        if (t.id == id) {
            t.status = status;
            if (!detail.trimmed().isEmpty()) t.detail = compactLine(detail, 120);
            return &t;
        }
    }
    return nullptr;
}

bool CallSession::hasTask(quint64 id) const {
    return std::any_of(tasks_.cbegin(), tasks_.cend(), [id](const SideTask &t) { return t.id == id; });
}

QString CallSession::formatDuration(int seconds) {
    const int s = std::max(0, seconds);
    return u"%1:%2"_s.arg(s / 60, 2, 10, QChar(u'0')).arg(s % 60, 2, 10, QChar(u'0'));
}

QString CallSession::shortTitle(const QString &text) {
    QString s = text.simplified();
    if (s.size() > 56) s = s.left(55).trimmed() + u"…"_s;
    return s;
}

QString CallSession::buildSummary(const QDateTime &now) const {
    const int secs = durationSeconds(now);
    QStringList lines;
    lines.append(u"Call Summary · %1 · %2 turn(s) · %3 side-by-side task(s)"_s
                     .arg(formatDuration(secs))
                     .arg(turns_.size())
                     .arg(tasks_.size()));

    if (turns_.isEmpty() && tasks_.isEmpty()) {
        lines.append(u"• Short call — no spoken turns were recorded."_s);
        return lines.join(u"\n"_s);
    }

    QStringList topics;
    QStringList highlights;
    for (const Turn &t : turns_) {
        if (t.speaker == u"user"_s) {
            const QString line = compactLine(t.text, 120);
            if (!topics.contains(line) && topics.size() < 6) topics.append(line);
        } else if (t.speaker == u"nexa"_s && !t.isWorkTask) {
            const QString line = compactLine(t.text, 130);
            if (!highlights.contains(line) && highlights.size() < 5) highlights.append(line);
        }
    }

    if (!topics.isEmpty()) {
        lines.append(QString());
        lines.append(u"Topics discussed:"_s);
        for (const QString &topic : topics) lines.append(u"• "_s + topic);
    }

    if (!tasks_.isEmpty()) {
        lines.append(QString());
        lines.append(u"Work started side-by-side:"_s);
        for (const SideTask &task : tasks_) {
            const QString icon = task.status == u"done"_s    ? u"✓"_s
                               : task.status == u"failed"_s  ? u"✗"_s
                                                             : u"⏳"_s;
            QString row = u"%1 %2 (%3)"_s.arg(icon, task.title, task.status);
            if (!task.detail.isEmpty()) row += u" — "_s + task.detail;
            lines.append(row);
        }
    }

    if (!highlights.isEmpty()) {
        lines.append(QString());
        lines.append(u"Key responses:"_s);
        for (const QString &h : highlights) lines.append(u"• "_s + h);
    }

    int running = 0;
    for (const SideTask &task : tasks_) {
        if (task.status == u"running"_s) ++running;
    }
    if (running > 0) {
        lines.append(QString());
        lines.append(u"Next: %1 task(s) still running on your PC's Agents Room."_s.arg(running));
    }
    return lines.join(u"\n"_s);
}

QString CallSession::buildTranscript() const {
    QStringList lines;
    for (const Turn &t : turns_) {
        const QString who = t.speaker == u"user"_s ? u"You"_s
                          : t.speaker == u"nexa"_s ? u"Nexa"_s
                                                   : u"Task"_s;
        const QString ts = t.timestamp.toLocalTime().toString(u"HH:mm:ss"_s);
        lines.append(u"[%1] %2: %3"_s.arg(ts, who, t.text));
    }
    return lines.join(u"\n"_s);
}

QString CallSession::buildSpokenRecap(const QDateTime &now) const {
    const int secs = durationSeconds(now);
    int userTurns = 0;
    QStringList topics;
    for (const Turn &t : turns_) {
        if (t.speaker == u"user"_s) {
            ++userTurns;
            if (topics.size() < 3) topics.append(compactLine(t.text, 48));
        }
    }
    int done = 0, running = 0, failed = 0;
    for (const SideTask &task : tasks_) {
        if (task.status == u"done"_s) ++done;
        else if (task.status == u"failed"_s) ++failed;
        else ++running;
    }
    if (userTurns == 0 && tasks_.isEmpty()) {
        return u"We just started the call — nothing to summarize yet."_s;
    }
    QString recap = u"Here is our call recap after %1. "_s.arg(formatDuration(secs));
    if (!topics.isEmpty()) {
        recap += u"We covered %1: %2. "_s.arg(userTurns == 1 ? u"one topic"_s : u"%1 points"_s.arg(userTurns),
                                              topics.join(u"; "_s));
    }
    if (!tasks_.isEmpty()) {
        QStringList counts;
        if (done > 0) counts.append(u"%1 finished"_s.arg(done));
        if (running > 0) counts.append(u"%1 still running"_s.arg(running));
        if (failed > 0) counts.append(u"%1 failed"_s.arg(failed));
        recap += u"Side-by-side tasks: %1. "_s.arg(counts.join(u", "_s));
    }
    recap += u"I also saved the full summary card on your screen."_s;
    return recap;
}

bool CallSession::isSummaryRequest(const QString &text) {
    static const QRegularExpression re(
        uR"(\b(?:summari[sz]e|recap|summary of|give me (?:a |the )?(?:summary|recap)|what did we (?:talk|discuss))\b)"
        uR"(.*\b(?:call|talk|conversation|chat|session|so far|everything|today)?\b)"_s,
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression direct(
        uR"(\b(?:call summary|call recap|summari[sz]e (?:our|this|the) (?:call|talk|chat|conversation)|)"
        uR"(recap (?:our|this|the) (?:call|talk|chat|conversation)|what did we talk about|give me a call summary)\b)"_s,
        QRegularExpression::CaseInsensitiveOption);
    const QString trimmed = text.trimmed();
    if (direct.match(trimmed).hasMatch()) return true;
    return trimmed.size() <= 48 && re.match(trimmed).hasMatch()
           && (trimmed.contains(u"call"_s, Qt::CaseInsensitive) || trimmed.contains(u"talk"_s, Qt::CaseInsensitive)
               || trimmed.contains(u"recap"_s, Qt::CaseInsensitive)
               || trimmed.contains(u"summary"_s, Qt::CaseInsensitive));
}

bool CallSession::isWorkRequest(const QString &text) {
    const QString t = text.trimmed();
    if (t.size() < 5 || isSummaryRequest(t)) return false;

    // Pure greetings / short conversational questions stay in fast direct reply.
    static const QRegularExpression chatOnly(
        uR"(^(?:hi|hello|hey|yo|good (?:morning|afternoon|evening)|how are you|what'?s up|thanks?|thank you|)"
        uR"(ok(?:ay)?|cool|nice|great|bye|goodbye|see you|tell me a joke|who are you|what time is it)[\s!?.]*$)"_s,
        QRegularExpression::CaseInsensitiveOption);
    if (chatOnly.match(t).hasMatch()) return false;

    // Actionable verbs indicating PC, coding, web, document, desktop, or phone work to run side-by-side.
    static const QRegularExpression workStart(
        uR"(^(?:please\s+|can you\s+|could you\s+|go ahead and\s+|also\s+|now\s+|start\s+|nexa[,\s]+)*)"
        uR"(\b(?:open|close|launch|start|run|execute|build|compile|deploy|push|commit|install|uninstall|download|)"
        uR"(upload|create|make|write|draft|generate|refactor|debug|fix|implement|test|edit|update|delete|remove|)"
        uR"(move|copy|rename|organize|sort|compress|extract|backup|search|browse|navigate|google|check|explore|)"
        uR"(research|investigate|analyze|analyse|audit|scan|scrape|click|tap|type|press|scroll|screenshot|)"
        uR"(take a screenshot|send|email|mail|fill|book|play|pause|mute|unmute|set volume|volume|lock|restart|)"
        uR"(shutdown|schedule|remind|add a note|save a note|note that|work on|finish|complete)\b)"_s,
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression explicitParallel(
        uR"(\b(?:in the background|side by side|while we talk|on my pc|on the computer|on my screen|on my phone)\b)"_s,
        QRegularExpression::CaseInsensitiveOption);

    return workStart.match(t).hasMatch() || explicitParallel.match(t).hasMatch();
}

} // namespace nexa
