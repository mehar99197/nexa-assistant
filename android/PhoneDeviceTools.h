#pragma once

#include <QJsonObject>
#include <QString>

#include <optional>

namespace nexa {

class IPhoneDeviceController;
class ToolRegistry;

// Result of the zero-AI local fast path for instant (< 20 ms) bilingual English + Roman Urdu
// Android device commands ("open YouTube", "flashlight on", "volume 70", "torch jalao", etc.).
struct FastAndroidCommand {
    QString tool;
    QJsonObject arguments;
    QString spokenAck;
};

// Registers all 19 Android device-control ITools into `registry` backed by `controller`.
void registerPhoneDeviceTools(ToolRegistry *registry, IPhoneDeviceController *controller);

// Pure zero-AI bilingual EN / Roman-Urdu matcher for instant single-step Android commands.
// Deliberately declines multi-step compound utterances ("open YouTube and search ...") so the
// Pro Nexa AI agentic loop handles them completely.
[[nodiscard]] std::optional<FastAndroidCommand> matchFastAndroidCommand(const QString &utterance);

// Belt-and-suspenders C++ redaction: ensures any JSON snapshot node marked password=true never
// carries raw text or descriptions into prompts or logs even if a custom test/bridge omits redaction.
[[nodiscard]] QString redactPasswordFieldsInSnapshot(const QString &snapshotJson);

// Formats raw android_device_info JSON into a concise natural spoken reply (battery, charging, network).
[[nodiscard]] QString formatAndroidDeviceInfoReply(const QString &raw);

} // namespace nexa
