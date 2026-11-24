#include "core/ai/AgyEvents.h"

#include <QRegularExpression>

using namespace Qt::StringLiterals;

namespace nexa {

QStringList AgyEvents::parseModels(const QString &output) {
    QStringList models;
    for (const QString &line : output.split(u'\n')) {
        const qsizetype tab = line.indexOf(u'\t');
        if (tab <= 0) continue;     // "Fetching available models..." and the like
        models.append(line.left(tab).trimmed());
    }
    return models;
}

Error AgyEvents::notSignedInError() {
    return Error{ErrorCode::Unauthorized, u"agy is not signed in — run agy once in a terminal to sign in"_s};
}

Error AgyEvents::unknownModelError(const QString &model, const QStringList &availableModels) {
    return Error{ErrorCode::NotFound,
                 u"agy has no model \"%1\" — choose one in the toolbar%2"_s.arg(
                     model, availableModels.isEmpty() ? QString() : u" (%1)"_s.arg(availableModels.join(u", "_s)))};
}

Error AgyEvents::exitError(int exitCode, const QString &stderrTail) {
    if (stderrTail.contains(u"authenticat"_s, Qt::CaseInsensitive)) return notSignedInError();
    const QStringList lines = stderrTail.trimmed().split(u'\n', Qt::SkipEmptyParts);
    const QString last = lines.isEmpty() ? u"no message"_s : lines.last().trimmed();
    return Error{ErrorCode::ConnectionRefused, u"agy stopped (exit %1): %2"_s.arg(exitCode).arg(last)};
}

Error AgyEvents::resultError(const QString &error, const QStringList &availableModels) {
    // A model agy does not have: print-mode wording ("model X is not recognized… Available models:…")
    // and ACP `session/set_model` wording ("Unknown model ID: X").
    static const QRegularExpression unknown(u"model (\\S+) is not recognized"_s);
    if (const QRegularExpressionMatch match = unknown.match(error); match.hasMatch()) {
        QStringList available;
        const qsizetype list = error.indexOf(u"Available models:"_s);
        if (list >= 0) {
            for (const QString &line : error.mid(list).split(u'\n').mid(1)) {
                if (!line.trimmed().isEmpty()) available.append(line.trimmed());
            }
        }
        return unknownModelError(match.captured(1), available.isEmpty() ? availableModels : available);
    }
    static const QRegularExpression unknownAcp(u"unknown model id:\\s*(\\S+)"_s,
                                               QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch match = unknownAcp.match(error); match.hasMatch()) {
        return unknownModelError(match.captured(1), availableModels);
    }
    const QString lower = error.toLower();
    if (lower.contains(u"quota"_s) || lower.contains(u"exhausted"_s) || lower.contains(u"rate limit"_s)
        || lower.contains(u"429"_s)) {
        return Error{ErrorCode::Http, u"HTTP 429: agy: "_s + error};
    }
    return Error{ErrorCode::Unknown, u"agy: "_s + error};
}

} // namespace nexa
