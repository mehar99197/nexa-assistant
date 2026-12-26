#pragma once

#include <QString>

namespace nexa {

// Pure wake-word matcher & command extractor shared conceptually with NexaWakeParser.java.
// Recognizes "Hey Nexa", "OK Nexa", "Nexa <command>", and common ASR phonetic near-misses
// while rejecting ordinary speech that does not address Nexa.
struct WakeParseResult {
    bool matched{false};
    bool hasCommand{false};
    QString command;
    QString matchedPhrase;
};

class WakeWordParser {
public:
    [[nodiscard]] static WakeParseResult parse(const QString &utterance);
};

} // namespace nexa
