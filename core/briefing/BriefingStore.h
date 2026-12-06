#pragma once

#include "core/Result.h"

#include <QDate>
#include <QList>
#include <QObject>
#include <QString>

namespace nexa {

struct BriefingPick {
    QString tag;            // "From your work", "Something you follow", "For your goals", "Tech", ...
    QString title;
    QString summary;
    QString prompt;         // what clicking "Talk about this" submits to Nexa

    bool operator==(const BriefingPick &) const = default;
};

struct DailyBriefing {
    QDate date;
    QString location;       // e.g. "Multan"
    QString weather;        // e.g. "14°"
    QString overview;
    QList<BriefingPick> picks;
};

// Persists "Your World" daily 3 topic picks in briefing.json and parses AI-generated JSON briefings.
class BriefingStore : public QObject {
    Q_OBJECT
public:
    explicit BriefingStore(QString path = defaultPath(), QObject *parent = nullptr);

    static QString defaultPath();
    static DailyBriefing defaultBriefing();
    static Result<DailyBriefing> parseAiReply(const QString &text, const QString &fallbackLocation = {});

    Result<void> load();
    Result<void> save() const;

    const DailyBriefing &current() const { return current_; }
    void setBriefing(DailyBriefing briefing);

signals:
    void changed();

private:
    QString path_;
    DailyBriefing current_;
};

} // namespace nexa
