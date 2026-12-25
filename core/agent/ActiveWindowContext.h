#pragma once

#include <QString>
#include <QStringList>

namespace nexa {

// Privacy-filtered snapshot of the user's foreground desktop window.
// When `sensitive` is true, `appName` and `windowTitle` are stripped immediately in RAM so
// password vault titles, private/incognito tabs, `.env`/key paths, and user-blocked apps never
// enter system prompts, logs, or Quick Assist clipboard auto-ingest.
struct ActiveWindowInfo {
    QString appName;
    QString windowTitle;
    bool sensitive{false};
    QString privacyReason;
    qint64 observedAtMs{0};

    bool isEmpty() const { return appName.isEmpty() && windowTitle.isEmpty() && !sensitive; }
    bool operator==(const ActiveWindowInfo &) const = default;
};

// Pure classifier & prompt formatter (Strategy) for Pillar 3 Active-Window Awareness.
class ActiveWindowContext {
public:
    static constexpr int kMaxTitleChars = 180;

    static bool isIgnoredApp(const QString &appName, const QString &windowTitle = {});

    static ActiveWindowInfo evaluate(const QString &rawAppName, const QString &rawWindowTitle,
                                     const QStringList &customBlockedApps = {}, qint64 observedAtMs = 0);

    static QString promptSentence(const ActiveWindowInfo &info);
};

} // namespace nexa
