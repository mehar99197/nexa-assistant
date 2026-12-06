#pragma once

#include "core/Result.h"

#include <QDateTime>
#include <QList>
#include <QObject>
#include <QString>

namespace nexa {

struct VisualMemory {
    QString id;
    QString imagePath;
    QString caption;
    QString story;
    QDateTime createdAt;
};

// Stores visual memories (photos + stories) locally in visual-memories/ (Stonic 3.1.25 inspired).
class VisualMemoryStore : public QObject {
    Q_OBJECT
public:
    explicit VisualMemoryStore(QString directory = defaultDirectory(), QObject *parent = nullptr);

    static QString defaultDirectory();

    Result<void> load();
    Result<void> save() const;

    const QList<VisualMemory> &items() const { return items_; }
    Result<VisualMemory> addFromFile(const QString &sourceImagePath, const QString &caption, const QString &story);
    Result<void> remove(const QString &id);

signals:
    void changed();

private:
    QString indexPath() const;

    QString directory_;
    QList<VisualMemory> items_;
};

} // namespace nexa
