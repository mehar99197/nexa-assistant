#include "system/input/HelperInputBackend.h"

#include "system/helper/HelperClient.h"

#include <QPoint>
#include <QPointer>
#include <QTimer>

#include <memory>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr int kClickHoldMs = 25;
constexpr int kInterClickGapMs = 55;

// A plain Result<void> callback that forwards to a Done with no note.
HelperClient::Done forward(IInputBackend::Done done) {
    return [done = std::move(done)](Result<void> result) {
        if (!result) {
            done(result.error());
            return;
        }
        done(QString());
    };
}

} // namespace

HelperInputBackend::HelperInputBackend(HelperClient *helper, QObject *parent)
    : IInputBackend(parent), helper_(helper) {}

QString HelperInputBackend::name() const {
    return u"root helper (uinput)"_s;
}

QString HelperInputBackend::reach() const {
    return tr("every window, Wayland and X11 alike");
}

void HelperInputBackend::typeText(const QString &text, Done done) {
    helper_->typeText(text, [done = std::move(done)](Result<QString> skipped) {
        if (!skipped) {
            done(skipped.error());
            return;
        }
        if (skipped.value().isEmpty()) {
            done(QString());
            return;
        }
        done(tr("These characters are not on a US keyboard and were left out: %1").arg(skipped.value()));
    });
}

void HelperInputBackend::pressKeys(const QList<int> &keyCodes, Done done) {
    helper_->pressKeys(keyCodes, forward(std::move(done)));
}

void HelperInputBackend::mouseMove(int dx, int dy, Done done) {
    helper_->mouseMove(dx, dy, forward(std::move(done)));
}

void HelperInputBackend::mouseMoveAbs(int x, int y, int screenWidth, int screenHeight, Done done) {
    helper_->mouseMoveAbs(x, y, screenWidth, screenHeight, forward(std::move(done)));
}

void HelperInputBackend::mouseScroll(int dx, int dy, Done done) {
    helper_->mouseScroll(dx, dy, forward(std::move(done)));
}

void HelperInputBackend::mouseDrag(int fromX, int fromY, int toX, int toY, int screenWidth, int screenHeight,
                                   int button, Done done) {
    struct DragState {
        QList<QPoint> points;
        int width{0};
        int height{0};
        int button{1};
        Done done;
    };

    auto state = std::make_shared<DragState>();
    state->width = screenWidth;
    state->height = screenHeight;
    state->button = button;
    state->done = std::move(done);
    constexpr int kSteps = 4;
    const int steps = (fromX == toX && fromY == toY) ? 1 : kSteps;
    state->points.reserve(steps);
    for (int i = 1; i <= steps; ++i) {
        state->points.append(QPoint(fromX + (toX - fromX) * i / steps, fromY + (toY - fromY) * i / steps));
    }

    const QPointer<HelperInputBackend> self(this);
    auto moveNext = std::make_shared<std::function<void(qsizetype)>>();
    const std::weak_ptr<std::function<void(qsizetype)>> weakNext(moveNext);
    *moveNext = [self, state, weakNext](qsizetype idx) {
        if (!self) {
            state->done(Error{ErrorCode::Cancelled, tr("Input backend closed during drag.")});
            return;
        }
        if (idx >= state->points.size()) {
            self->helper_->mouseButton(state->button, false, forward(std::move(state->done)));
            return;
        }
        const QPoint pt = state->points.at(idx);
        auto keep = weakNext.lock();
        self->helper_->mouseMoveAbs(pt.x(), pt.y(), state->width, state->height,
                                    [self, state, idx, keep = std::move(keep)](Result<void> moved) {
            if (!moved) {
                const Error err = moved.error();
                if (self) {
                    self->helper_->mouseButton(state->button, false, [state, err](Result<void>) { state->done(err); });
                } else {
                    state->done(err);
                }
                return;
            }
            if (keep && *keep) (*keep)(idx + 1);
        });
    };

    helper_->mouseMoveAbs(fromX, fromY, screenWidth, screenHeight, [self, state, moveNext](Result<void> positioned) {
        if (!positioned) {
            state->done(positioned.error());
            return;
        }
        if (!self) {
            state->done(Error{ErrorCode::Cancelled, tr("Input backend closed during drag.")});
            return;
        }
        self->helper_->mouseButton(state->button, true, [state, moveNext](Result<void> pressed) {
            if (!pressed) {
                state->done(pressed.error());
                return;
            }
            (*moveNext)(0);
        });
    });
}

void HelperInputBackend::mouseClick(int button, int count, Done done) {
    clickStep(button, qBound(1, count, 3), true, std::move(done));
}

void HelperInputBackend::clickStep(int button, int remaining, bool down, Done done) {
    const QPointer<HelperInputBackend> self(this);
    helper_->mouseButton(button, down, [self, button, remaining, down, done = std::move(done)](Result<void> result) mutable {
        if (!result) {
            done(result.error());
            return;
        }
        if (!self) {
            done(Error{ErrorCode::Cancelled, tr("Input backend closed during click.")});
            return;
        }
        if (down) {
            QTimer::singleShot(kClickHoldMs, self, [self, button, remaining, done = std::move(done)]() mutable {
                if (!self) {
                    done(Error{ErrorCode::Cancelled, tr("Input backend closed during click.")});
                    return;
                }
                self->clickStep(button, remaining, false, std::move(done));    // release what was just pressed
            });
            return;
        }
        if (remaining > 1) {
            QTimer::singleShot(kInterClickGapMs, self, [self, button, remaining, done = std::move(done)]() mutable {
                if (!self) {
                    done(Error{ErrorCode::Cancelled, tr("Input backend closed during click.")});
                    return;
                }
                self->clickStep(button, remaining - 1, true, std::move(done));
            });
            return;
        }
        done(QString());
    });
}

} // namespace nexa
