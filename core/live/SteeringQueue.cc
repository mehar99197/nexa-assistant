#include "core/live/SteeringQueue.h"

#include <QDateTime>
#include <QStringList>

using namespace Qt::StringLiterals;

namespace nexa {

void SteeringQueue::push(QString text, QString source, qint64 timestampMs) {
    const QString cleanedText = text.trimmed();
    if (cleanedText.isEmpty()) return;

    QString cleanedSource = source.trimmed();
    if (cleanedSource.isEmpty()) cleanedSource = u"live-text"_s;

    const qint64 ts = timestampMs > 0 ? timestampMs : QDateTime::currentMSecsSinceEpoch();

    if (notes_.size() >= kMaxNotes) {
        notes_.removeFirst();
    }
    notes_.append(SteeringNote{cleanedText, cleanedSource, ts});
}

bool SteeringQueue::isEmpty() const {
    return notes_.isEmpty();
}

int SteeringQueue::size() const {
    return int(notes_.size());
}

QList<SteeringNote> SteeringQueue::drain() {
    QList<SteeringNote> out;
    out.swap(notes_);
    return out;
}

void SteeringQueue::clear() {
    notes_.clear();
}

QString SteeringQueue::formatForAgent(const QList<SteeringNote> &notes) {
    if (notes.isEmpty()) return {};

    if (notes.size() == 1) {
        const SteeringNote &note = notes.first();
        const QString source = note.source.trimmed().isEmpty() ? u"live"_s : note.source.trimmed();
        return u"[Live steering from user (%1)]: %2\n"
               "Act on this IMMEDIATELY. If the user is redirecting or asking for a different task, "
               "DROP any conflicting previous steps and perform what they just asked right now."_s
            .arg(source, note.text.trimmed());
    }

    QStringList lines;
    lines.reserve(notes.size() + 2);
    lines.append(u"[Live steering from user — apply in order]:"_s);
    int index = 1;
    for (const SteeringNote &note : notes) {
        const QString source = note.source.trimmed().isEmpty() ? u"live"_s : note.source.trimmed();
        lines.append(u"%1. [%2] %3"_s.arg(index++).arg(source, note.text.trimmed()));
    }
    lines.append(u"Act on these instructions IMMEDIATELY. If the user redirected to a new task, "
                 "DROP any conflicting previous steps and perform what they just asked right now."_s);
    return lines.join(u'\n');
}

} // namespace nexa
