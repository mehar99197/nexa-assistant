#include "app/WindowsStartup.h"

#include <QCoreApplication>
#include <QDir>
#include <QSettings>

using namespace Qt::StringLiterals;

namespace nexa {

#ifdef Q_OS_WIN
namespace {
constexpr QLatin1StringView kRunKey{"HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run"};
constexpr QLatin1StringView kValueName{"NexaAssistant"};
} // namespace

bool WindowsStartup::isEnabled() {
    QSettings reg(QString(kRunKey), QSettings::NativeFormat);
    return !reg.value(QString(kValueName)).toString().isEmpty();
}

bool WindowsStartup::setEnabled(bool enabled, bool floatingMode) {
    QSettings reg(QString(kRunKey), QSettings::NativeFormat);
    if (!enabled) {
        reg.remove(QString(kValueName));
    } else {
        const QString exe = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
        const QString cmd = floatingMode ? u"\"%1\" --startup --floating"_s.arg(exe)
                                         : u"\"%1\" --startup"_s.arg(exe);
        reg.setValue(QString(kValueName), cmd);
    }
    reg.sync();
    return reg.status() == QSettings::NoError;
}
#else
bool WindowsStartup::isEnabled() { return false; }
bool WindowsStartup::setEnabled(bool, bool) { return false; }
#endif

} // namespace nexa
