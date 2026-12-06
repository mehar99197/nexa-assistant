#pragma once

#include <QString>

namespace nexa {

// Manages "Start with Windows" via HKCU\Software\Microsoft\Windows\CurrentVersion\Run.
class WindowsStartup {
public:
    static bool isEnabled();
    static bool setEnabled(bool enabled, bool floatingMode = false);
};

} // namespace nexa
