#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QRectF>
#include <QString>
#include <QStringList>

namespace nexa {

// One normalized screen region (0..1 fractions of frame width/height) to redact in RAM before
// JPEG compression so private regions (password managers, chats, API keys) never leave the PC.
struct PrivacyMask {
    QRectF normalizedRect;
    QString label;

    QJsonObject toJson() const;
    static PrivacyMask fromJson(const QJsonObject &json);

    bool operator==(const PrivacyMask &) const = default;
};

struct PrivacyAssessment {
    bool sensitive{false};
    QString matchedRule;
    QString reason;

    bool operator==(const PrivacyAssessment &) const = default;
};

// Pure policy classifier (Strategy / Rule Classifier) for Live Privacy Shield.
// Detects sensitive windows (password managers, incognito/private browsers, secret/key files,
// banking/2FA views, and user-blocked apps) in O(rules) with zero GUI or OS dependencies so
// ScreenStream can redact frames in RAM before any pixels are compressed or sent to an AI model.
class PrivacyShield {
public:
    static PrivacyAssessment classifyWindow(const QString &appName, const QString &windowTitle,
                                            const QStringList &customBlockedApps = {});

    // Clamps normalized mask coordinates strictly inside [0, 1] and drops empty/invalid masks.
    static QList<PrivacyMask> sanitizeMasks(const QList<PrivacyMask> &masks);

    // Parses a comma- or newline-separated list of custom blocked app/window keywords.
    static QStringList parseBlockedAppsText(const QString &text);
};

} // namespace nexa
