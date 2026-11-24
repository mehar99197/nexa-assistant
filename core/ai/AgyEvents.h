#pragma once

#include "core/Result.h"

#include <QString>
#include <QStringList>

namespace nexa {

// Pure parser and error-mapper (Adapter) for `agy models` output and agy failure text (both process
// exits and ACP error messages).
class AgyEvents {
public:
    // The ids of `agy models`' "id<TAB>name" lines.
    static QStringList parseModels(const QString &output);
    // The Unauthorized error Nexa expects when nobody is signed in to agy (matches ProviderRegistry::meansNotSignedIn).
    static Error notSignedInError();
    // The NotFound error for a model id agy does not have, naming what is available when known.
    static Error unknownModelError(const QString &model, const QStringList &availableModels = {});
    // agy ended before it answered: not signed in, or what it said last.
    static Error exitError(int exitCode, const QString &stderrTail);
    // An ACP or model failure: a quota or rate limit reads as HTTP 429, an unknown model as NotFound
    // (this provider cannot answer: the chain may ask another).
    static Error resultError(const QString &error, const QStringList &availableModels = {});
};

} // namespace nexa
