#pragma once

#include "system/input/IInputBackend.h"

#include <memory>

namespace nexa {

// Composite: one backend handles keyboard and relative pointer steps, while the positioner owns
// absolute pointer placement, clicks, scrolls and drags on the same compositor seat.
//
// Under GNOME's Wayland the root helper reaches every window for keyboard input but cannot place
// the pointer accurately — and splitting absolute motion (RemoteDesktop portal) from button clicks
// (/dev/uinput) creates a cross-device race where clicks fire before target apps receive pointer
// hover/enter events. Routing all pointer placement, clicks, scrolls and drags through the
// RemoteDesktop portal guarantees strict in-order delivery on a single compositor pointer seat.
class CombinedInputBackend : public IInputBackend {
    Q_OBJECT
public:
    CombinedInputBackend(std::unique_ptr<IInputBackend> primary, std::unique_ptr<IInputBackend> positioner,
                         QObject *parent = nullptr);

    QString name() const override;
    QString reach() const override;

    void typeText(const QString &text, Done done) override;
    void pressKeys(const QList<int> &keyCodes, Done done) override;
    void mouseMove(int dx, int dy, Done done) override;
    void mouseMoveAbs(int x, int y, int screenWidth, int screenHeight, Done done) override;
    void mouseClick(int button, int count, Done done) override;
    void mouseScroll(int dx, int dy, Done done) override;
    void mouseDrag(int fromX, int fromY, int toX, int toY, int screenWidth, int screenHeight, int button,
                   Done done) override;

private:
    std::unique_ptr<IInputBackend> primary_;
    std::unique_ptr<IInputBackend> positioner_;
};

} // namespace nexa
