#pragma once

#include <QString>

namespace nexa {

// What the PC handed the app when it started it over adb (app/PhoneLink), OR what Android's
// System Digital Assistant / "Hey Nexa" background wake service / Quick Settings tile passed
// when summoning Nexa.
struct LaunchIntent {
    QString address;    // "localhost:7777" through adb, or an https address on the Wi-Fi
    QString code;       // the six digits
    QString name;       // what the PC will list this phone as (optional)

    // Android System Digital Assistant & "Hey Nexa" wakeup extras.
    bool assistWake{false};
    QString voiceCommand;
    QString openMode;          // "assistant" | "live" | "setup" | "chat"
    bool fromBackground{false};

    bool isPairing() const { return !address.isEmpty() && !code.isEmpty(); }
    bool isAssistantLaunch() const { return assistWake || !voiceCommand.isEmpty() || !openMode.isEmpty(); }

    // The activity's intent on Android; empty elsewhere.
    static LaunchIntent fromActivity();
};

} // namespace nexa
