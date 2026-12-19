#pragma once

#include <QString>

namespace nexa {

// The system prompt's paragraph on spoken messages: answers that read well aloud, words that came from speech
// recognition (and may mix Urdu and English), a question back when a request is unclear — and, when the owner
// chose another wake name, that it answers to it. When `hasUrduVoice` is true (a native Urdu TTS voice such as
// Piper ur_PK is installed), asks for natural Urdu script (اردو) rather than Roman Urdu so speech sounds native.
QString voicePromptParagraph(const QString &wakeName, bool hasUrduVoice = false);

} // namespace nexa
