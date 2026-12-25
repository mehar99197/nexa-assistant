#include "core/live/PrivacyShield.h"

#include <QRegularExpression>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>
#include <vector>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

struct ShieldRule {
    const char16_t *pattern;
    const char16_t *ruleName;
    const char16_t *reason;
};

constexpr std::array kDefaultShieldRules{
    ShieldRule{
        u"\\b(?:1password|bitwarden|vaultwarden|keepass(?:xc)?|lastpass|dashlane|enpass|nordpass|proton\\s*pass|"
        u"roboform|keeper\\s+vault|seahorse|gnome\\s+passwords|kwallet|keychain\\s+access|"
        u"credential\\s+manager|passwords\\s+and\\s+keys)\\b",
        u"password-manager",
        u"Password manager detected — frame redacted locally",
    },
    ShieldRule{
        u"\\b(?:incognito|inprivate|private\\s+browsing|private\\s+window|tor\\s+browser)\\b",
        u"private-browser",
        u"Private browsing window detected — frame redacted locally",
    },
    ShieldRule{
        u"(?:^|[\\s/\\\\\\(\\[])(?:\\.env(?:\\.local|\\.dev|\\.development|\\.staging|\\.test|\\.prod|\\.production|\\.secret)?|"
        u"id_rsa|id_ed25519|authorized_keys|credentials\\.json|secrets\\.ya?ml|\\.npmrc|\\.netrc|"
        u"\\.aws/credentials)(?:$|[\\s\\)\\]:\\*])",
        u"secret-file",
        u"Sensitive credential/secret file open — frame redacted locally",
    },
    ShieldRule{
        u"\\b(?:online\\s+banking|internet\\s+banking|bank\\s+account|chase\\s+online|paypal\\s+checkout|"
        u"stripe\\s+dashboard|authenticator|authy|two-factor|2fa\\s+recovery|recovery\\s+codes|seed\\s+phrase|"
        u"metamask|phantom\\s+wallet|ledger\\s+live)\\b",
        u"finance-or-auth",
        u"Financial or 2FA window detected — frame redacted locally",
    },
};

struct CompiledRule {
    QRegularExpression regex;
    QString name;
    QString reason;
};

const std::vector<CompiledRule> &compiledDefaultRules() {
    static const std::vector<CompiledRule> rules = [] {
        std::vector<CompiledRule> out;
        out.reserve(kDefaultShieldRules.size());
        for (const ShieldRule &r : kDefaultShieldRules) {
            QRegularExpression re(QString::fromUtf16(r.pattern), QRegularExpression::CaseInsensitiveOption);
            re.optimize();
            out.push_back(CompiledRule{std::move(re), QString::fromUtf16(r.ruleName), QString::fromUtf16(r.reason)});
        }
        return out;
    }();
    return rules;
}

double finiteClamped(double v) {
    if (!std::isfinite(v)) return 0.0;
    return std::clamp(v, 0.0, 1.0);
}

} // namespace

QJsonObject PrivacyMask::toJson() const {
    return QJsonObject{
        {u"x"_s, normalizedRect.x()},
        {u"y"_s, normalizedRect.y()},
        {u"w"_s, normalizedRect.width()},
        {u"h"_s, normalizedRect.height()},
        {u"label"_s, label},
    };
}

PrivacyMask PrivacyMask::fromJson(const QJsonObject &json) {
    const double x = finiteClamped(json.value(u"x"_s).toDouble());
    const double y = finiteClamped(json.value(u"y"_s).toDouble());
    const double w = finiteClamped(json.value(u"w"_s).toDouble());
    const double h = finiteClamped(json.value(u"h"_s).toDouble());
    const double clampedW = std::min(w, 1.0 - x);
    const double clampedH = std::min(h, 1.0 - y);
    return PrivacyMask{
        .normalizedRect = QRectF(x, y, clampedW, clampedH),
        .label = json.value(u"label"_s).toString().trimmed(),
    };
}

PrivacyAssessment PrivacyShield::classifyWindow(const QString &appName, const QString &windowTitle,
                                                const QStringList &customBlockedApps) {
    const QString app = appName.trimmed();
    const QString title = windowTitle.trimmed();
    if (app.isEmpty() && title.isEmpty()) return {};

    const QString combined = app.isEmpty() ? title : (title.isEmpty() ? app : (app + u" — "_s + title));

    // 1. User-configured custom blocked apps/window keywords take top priority.
    for (const QString &rawPattern : customBlockedApps) {
        const QString kw = rawPattern.trimmed();
        if (kw.isEmpty()) continue;
        if (combined.contains(kw, Qt::CaseInsensitive)) {
            return PrivacyAssessment{
                .sensitive = true,
                .matchedRule = u"custom:"_s + kw,
                .reason = u"Privacy Shield blocked \"%1\" — frame redacted locally"_s.arg(kw),
            };
        }
    }

    // 2. Built-in high-precision rules for password managers, private windows, secrets, and banking/2FA.
    for (const CompiledRule &rule : compiledDefaultRules()) {
        if (rule.regex.match(combined).hasMatch()) {
            return PrivacyAssessment{
                .sensitive = true,
                .matchedRule = rule.name,
                .reason = rule.reason,
            };
        }
    }

    return {};
}

QList<PrivacyMask> PrivacyShield::sanitizeMasks(const QList<PrivacyMask> &masks) {
    QList<PrivacyMask> out;
    out.reserve(masks.size());
    for (const PrivacyMask &m : masks) {
        const QRectF nr = m.normalizedRect.normalized();
        const double x = finiteClamped(nr.x());
        const double y = finiteClamped(nr.y());
        const double x2 = finiteClamped(nr.right());
        const double y2 = finiteClamped(nr.bottom());
        const double w = x2 - x;
        const double h = y2 - y;
        if (w <= 0.001 || h <= 0.001) continue;
        out.append(PrivacyMask{.normalizedRect = QRectF(x, y, w, h), .label = m.label.trimmed()});
    }
    return out;
}

QStringList PrivacyShield::parseBlockedAppsText(const QString &text) {
    QStringList out;
    const QStringList parts = text.split(QRegularExpression(u"[,;\\n]+"_s), Qt::SkipEmptyParts);
    for (const QString &part : parts) {
        const QString clean = part.trimmed();
        if (!clean.isEmpty() && !out.contains(clean, Qt::CaseInsensitive)) {
            out.append(clean);
        }
    }
    return out;
}

} // namespace nexa
