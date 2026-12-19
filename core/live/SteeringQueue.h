#pragma once

#include <QList>
#include <QString>

namespace nexa {

struct SteeringNote {
    QString text;
    QString source;      // live-voice | live-text
    qint64 timestampMs{0};

    bool operator==(const SteeringNote &) const = default;
};

// Pure FIFO queue buffering live mid-run steering instructions from the user (voice or text)
// until the Agent injects them at the next turn boundary without cancelling the active task.
class SteeringQueue {
public:
    static constexpr int kMaxNotes = 32;

    void push(QString text, QString source, qint64 timestampMs = 0);
    bool isEmpty() const;
    int size() const;
    QList<SteeringNote> drain();
    void clear();

    // Formats drained notes into a single high-priority user steering message for Agent injection.
    static QString formatForAgent(const QList<SteeringNote> &notes);

private:
    QList<SteeringNote> notes_;
};

} // namespace nexa
