#include "system/input/CombinedInputBackend.h"

namespace nexa {

CombinedInputBackend::CombinedInputBackend(std::unique_ptr<IInputBackend> primary,
                                           std::unique_ptr<IInputBackend> positioner, QObject *parent)
    : IInputBackend(parent), primary_(std::move(primary)), positioner_(std::move(positioner)) {}

QString CombinedInputBackend::name() const {
    return primary_->name();
}

QString CombinedInputBackend::reach() const {
    return primary_->reach();
}

void CombinedInputBackend::typeText(const QString &text, Done done) {
    primary_->typeText(text, std::move(done));
}

void CombinedInputBackend::pressKeys(const QList<int> &keyCodes, Done done) {
    primary_->pressKeys(keyCodes, std::move(done));
}

void CombinedInputBackend::mouseMove(int dx, int dy, Done done) {
    primary_->mouseMove(dx, dy, std::move(done));
}

void CombinedInputBackend::mouseMoveAbs(int x, int y, int screenWidth, int screenHeight, Done done) {
    positioner_->mouseMoveAbs(x, y, screenWidth, screenHeight, std::move(done));
}

// Click and scroll also use the positioner (RemoteDesktop portal on Wayland) so absolute motion,
// hover/enter, button press/release and wheel events all serialize on the same compositor pointer
// seat instead of racing between D-Bus portal motion and kernel /dev/uinput buttons.
void CombinedInputBackend::mouseClick(int button, int count, Done done) {
    positioner_->mouseClick(button, count, std::move(done));
}

void CombinedInputBackend::mouseScroll(int dx, int dy, Done done) {
    positioner_->mouseScroll(dx, dy, std::move(done));
}

// Drag uses the positioner (RemoteDesktop portal on Wayland) so press, absolute motion and release
// all originate from the same compositor pointer seat.
void CombinedInputBackend::mouseDrag(int fromX, int fromY, int toX, int toY, int screenWidth, int screenHeight,
                                     int button, Done done) {
    positioner_->mouseDrag(fromX, fromY, toX, toY, screenWidth, screenHeight, button, std::move(done));
}

} // namespace nexa
