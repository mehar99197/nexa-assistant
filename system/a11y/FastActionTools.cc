#include "system/a11y/FastActionTools.h"

#include "core/tools/FunctionTool.h"
#include "core/tools/ToolArguments.h"
#include "core/tools/ToolRegistry.h"
#include "proto/KeyMap.h"
#include "system/a11y/IScreenReader.h"
#include "system/a11y/ScreenOutline.h"
#include "system/helper/HelperClient.h"
#include "system/input/IInputBackend.h"
#include "system/input/MouseTakeoverGuard.h"
#include "system/screen/FrameDiff.h"
#include "system/screen/IScreenStream.h"

#include <QBuffer>
#include <QClipboard>
#include <QCursor>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QObject>
#include <QScreen>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

using namespace toolargs;

constexpr int kMaxBatchSteps = 20;
constexpr int kMaxMultiClickTargets = 20;
constexpr int kDefaultMultiClickIntervalMs = 15;
constexpr int kMinZoomExtent = 16;
constexpr int kMaxCoord = 100'000;
constexpr int kMaxRelMove = 10'000;
constexpr int kMaxScrollSteps = 100;
constexpr qsizetype kMaxTypedChars = 2'000;
constexpr int kMaxWaitMs = 10'000;
constexpr int kDefaultHoverMs = 150;
constexpr int kMaxHoverMs = 5'000;
constexpr int kDefaultWaitStableMs = 1'500;
constexpr int kMinWaitStableMs = 50;
constexpr int kStablePollMs = 40;
constexpr double kStableChangeThreshold = 0.01;
constexpr int kCompactA11yMaxLines = 60;
constexpr int kCompactA11yMaxChars = 2'500;

QSize primaryScreenPixelSize() {
    const QScreen *screen = QGuiApplication::primaryScreen();
    if (!screen) return {};
    const QSize logical = screen->geometry().size();
    const double ratio = screen->devicePixelRatio();
    return QSize(int(std::lround(logical.width() * ratio)), int(std::lround(logical.height() * ratio)));
}

Result<int> parseButton(const QJsonObject &obj, int defaultButton, int stepIdx) {
    if (!obj.contains(u"button"_s)) return defaultButton;
    const QJsonValue val = obj.value(u"button"_s);
    if (val.isString()) {
        const QString name = val.toString().trimmed().toLower();
        if (name == u"left"_s || name == u"1"_s) return 1;
        if (name == u"right"_s || name == u"2"_s) return 2;
        if (name == u"middle"_s || name == u"3"_s) return 3;
        return Error{ErrorCode::InvalidArgument,
                     u"Step %1: invalid button \"%2\" (expected left/right/middle or 1..3)."_s.arg(stepIdx + 1).arg(name)};
    }
    const std::optional<int> num = intArg(obj, u"button"_s);
    if (!num || *num < 1 || *num > 3) {
        return Error{ErrorCode::InvalidArgument,
                     u"Step %1: button must be 1 (left), 2 (right), or 3 (middle)."_s.arg(stepIdx + 1)};
    }
    return *num;
}

Result<void> validateCoord(int value, const QString &name, int stepIdx) {
    if (value < 0 || value > kMaxCoord) {
        return Error{ErrorCode::InvalidArgument,
                     u"Step %1: \"%2\" (%3) must be between 0 and %4."_s.arg(stepIdx + 1).arg(name).arg(value).arg(kMaxCoord)};
    }
    return {};
}

QString parseKeysString(const QJsonObject &obj) {
    const QJsonValue v = obj.contains(u"keys"_s)  ? obj.value(u"keys"_s)
                         : obj.contains(u"key"_s) ? obj.value(u"key"_s)
                                                  : obj.value(u"text"_s);
    if (v.isString()) return v.toString().trimmed();
    if (v.isArray()) {
        QStringList parts;
        for (const QJsonValue &entry : v.toArray()) {
            const QString s = entry.toString().trimmed();
            if (!s.isEmpty()) parts.append(s);
        }
        return parts.join(u'+');
    }
    return {};
}

// Converts Python-style single-quoted list/dict literals (which some fast tool-calling models
// occasionally emit for stringified `actions` arguments) into valid JSON.
QString pythonLikeToJson(const QString &input) {
    QString out;
    out.reserve(input.size() + 16);
    bool inSingle = false;
    bool inDouble = false;
    for (qsizetype i = 0; i < input.size(); ++i) {
        const QChar ch = input.at(i);
        if (inSingle) {
            if (ch == u'\\' && i + 1 < input.size()) {
                const QChar next = input.at(++i);
                if (next == u'\'') {
                    out.append(u'\'');
                } else {
                    out.append(u'\\');
                    out.append(next);
                }
            } else if (ch == u'\'') {
                out.append(u'"');
                inSingle = false;
            } else if (ch == u'"') {
                out.append(u"\\\""_s);
            } else {
                out.append(ch);
            }
            continue;
        }
        if (inDouble) {
            out.append(ch);
            if (ch == u'\\' && i + 1 < input.size()) {
                out.append(input.at(++i));
            } else if (ch == u'"') {
                inDouble = false;
            }
            continue;
        }
        if (ch == u'\'') {
            out.append(u'"');
            inSingle = true;
            continue;
        }
        if (ch == u'"') {
            out.append(u'"');
            inDouble = true;
            continue;
        }
        // Outside quotes: translate Python True/False/None tokens when bounded by non-identifier chars.
        const auto matchWord = [&](QStringView word, QStringView replacement) -> bool {
            if (i + word.size() > input.size()) return false;
            if (QStringView(input).mid(i, word.size()) != word) return false;
            const bool leftOk = (i == 0) || (!input.at(i - 1).isLetterOrNumber() && input.at(i - 1) != u'_');
            const bool rightOk = (i + word.size() == input.size())
                                 || (!input.at(i + word.size()).isLetterOrNumber() && input.at(i + word.size()) != u'_');
            if (!leftOk || !rightOk) return false;
            out.append(replacement);
            i += word.size() - 1;
            return true;
        };
        if (matchWord(u"True", u"true") || matchWord(u"False", u"false") || matchWord(u"None", u"null")) {
            continue;
        }
        out.append(ch);
    }
    return out;
}

std::optional<QJsonArray> extractActionsArray(const QJsonValue &raw) {
    if (raw.isArray()) return raw.toArray();
    if (!raw.isString()) return std::nullopt;
    const QString text = raw.toString().trimmed();
    if (!text.startsWith(u'[')) return std::nullopt;
    QJsonParseError err{};
    QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8(), &err);
    if (err.error == QJsonParseError::NoError && doc.isArray()) return doc.array();
    const QString normalized = pythonLikeToJson(text);
    doc = QJsonDocument::fromJson(normalized.toUtf8(), &err);
    if (err.error == QJsonParseError::NoError && doc.isArray()) return doc.array();
    return std::nullopt;
}

bool stepRequiresInput(const ActionStep &step) {
    return step.op != u"wait"_s && step.op != u"wait_stable"_s && step.op != u"zoom"_s;
}

struct MappedPoint {
    int x{0};
    int y{0};
    QSize screen;
};

Result<MappedPoint> mapPoint(int x, int y, bool imageSpace, const std::optional<ScreenFrame> &frame) {
    QSize screen = primaryScreenPixelSize();
    int realX = x;
    int realY = y;

    if (imageSpace && frame && frame->realSize.isValid() && frame->scale > 0.0) {
        screen = frame->realSize;
        realX = int(std::lround(x * frame->scale));
        realY = int(std::lround(y * frame->scale));
    } else if (!screen.isValid() && frame && frame->realSize.isValid()) {
        screen = frame->realSize;
    }

    if (!screen.isValid() || screen.width() <= 0 || screen.height() <= 0) {
        return Error{ErrorCode::NotSupported, u"The screen size is unknown; capture a frame first."_s};
    }

    realX = qBound(0, realX, screen.width() - 1);
    realY = qBound(0, realY, screen.height() - 1);
    return MappedPoint{realX, realY, screen};
}

bool needsClipboardPaste(const QString &text) {
    for (const QChar ch : text) {
        if (ch == u'\n' || ch == u'\t') continue;
        if (!keymap::forCharacter(ch).has_value()) return true;
    }
    return false;
}

bool stepMovesPointer(const ActionStep &step) {
    if (step.op == u"drag"_s || step.op == u"hover"_s || step.op == u"multi_click"_s || step.op == u"move"_s) {
        return true;
    }
    if ((step.op == u"click"_s || step.op == u"double_click"_s || step.op == u"right_click"_s || step.op == u"scroll"_s)
        && step.x >= 0 && step.y >= 0) {
        return true;
    }
    return false;
}

QString summarizeStep(const ActionStep &step) {
    if (step.op == u"move"_s) {
        if (step.dx != 0 || step.dy != 0) return u"move (%1,%2)"_s.arg(step.dx).arg(step.dy);
        return u"move (%1,%2)"_s.arg(step.x).arg(step.y);
    }
    if (step.op == u"click"_s || step.op == u"double_click"_s || step.op == u"right_click"_s) {
        const QString opName = (step.op == u"click"_s && step.count > 1) ? u"click x%1"_s.arg(step.count) : step.op;
        if (step.x >= 0 && step.y >= 0) return u"%1 (%2,%3)"_s.arg(opName).arg(step.x).arg(step.y);
        return opName;
    }
    if (step.op == u"multi_click"_s) {
        return u"multi_click (%1 targets)"_s.arg(step.targets.size());
    }
    if (step.op == u"drag"_s) {
        return u"drag (%1,%2)->(%3,%4)"_s.arg(step.x).arg(step.y).arg(step.toX).arg(step.toY);
    }
    if (step.op == u"hover"_s) return u"hover (%1,%2)"_s.arg(step.x).arg(step.y);
    if (step.op == u"type"_s) return u"type %1 chars"_s.arg(step.text.size());
    if (step.op == u"paste"_s) return u"paste %1 chars"_s.arg(step.text.size());
    if (step.op == u"key"_s) return u"key %1"_s.arg(step.keys);
    if (step.op == u"scroll"_s) return u"scroll (%1,%2)"_s.arg(step.dx).arg(step.dy);
    if (step.op == u"wait"_s) return u"wait %1ms"_s.arg(step.ms);
    if (step.op == u"wait_stable"_s) return u"wait_stable"_s;
    if (step.op == u"zoom"_s) return u"zoom (%1,%2 %3x%4)"_s.arg(step.x).arg(step.y).arg(step.w).arg(step.h);
    return step.op;
}

struct SharedState {
    FastActionDeps deps;
    quint64 generation{0};
    QObject anchor;
    std::function<void()> cancelActive;
};

struct BatchRun : public std::enable_shared_from_this<BatchRun> {
    std::shared_ptr<SharedState> shared;
    quint64 generation{0};
    IInputBackend *backend{nullptr};
    QList<ActionStep> steps;
    bool imageSpace{true};
    bool returnFrame{true};
    bool includeA11y{false};
    ITool::Done done;
    QStringList stepLog;
    bool finished{false};
    int activeGestures{0};
    bool movedPointer{false};
    bool keepPointerAtTarget{false};
    std::optional<QPoint> savedUserPointer;
    QSize savedPointerScreen;
    QElapsedTimer batchClock;
    qint64 actionsFinishedMs{0};
    QImage preActionImage;
    std::optional<ScreenFrame> zoomedFrame;
    QString zoomNote;
    QMetaObject::Connection activeStableConn;
    bool hadMutatingStep{false};

    QString speedMode() const {
        if (!shared->deps.actionSpeed) return u"fast"_s;
        return shared->deps.actionSpeed().trimmed().toLower();
    }

    int moveToClickSettleMs() const {
        const QString s = speedMode();
        if (s == u"deliberate"_s) return 35;
        if (s == u"balanced"_s) return 25;
        return 15;
    }

    int moveToScrollSettleMs() const {
        const QString s = speedMode();
        if (s == u"deliberate"_s) return 25;
        if (s == u"balanced"_s) return 20;
        return 12;
    }

    int postActionSettleMs() const {
        const QString s = speedMode();
        if (s == u"deliberate"_s) return 130;
        if (s == u"balanced"_s) return 75;
        return 45;
    }

    void startGesture() {
        if (shared->deps.takeoverGuard) {
            shared->deps.takeoverGuard->beginSyntheticGesture();
            ++activeGestures;
        }
    }

    void endGesture(std::optional<QPoint> finalPos = std::nullopt) {
        if (activeGestures > 0 && shared->deps.takeoverGuard) {
            --activeGestures;
            shared->deps.takeoverGuard->endSyntheticGesture(finalPos);
        }
    }

    bool isCancelled() const {
        return finished || generation != shared->generation;
    }

    void finish(Result<ToolResult> result) {
        if (finished) return;
        finished = true;
        if (activeStableConn) {
            QObject::disconnect(activeStableConn);
            activeStableConn = {};
        }
        while (activeGestures > 0) endGesture();
        if (shared->generation == generation) shared->cancelActive = nullptr;
        if (ITool::Done cb = std::exchange(done, nullptr)) {
            cb(std::move(result));
        }
    }

    void pasteViaClipboard(const QString &text, std::function<void(Result<QString>)> advance) {
        const Result<QList<int>> codes = keymap::parseChord(u"ctrl+v"_s);
        if (!codes) {
            finish(codes.error());
            return;
        }
        if (QClipboard *cb = QGuiApplication::clipboard()) {
            cb->setText(text);
        }
        const auto self = shared_from_this();
        QTimer::singleShot(35, &shared->anchor, [self, keys = codes.value(), advance = std::move(advance)]() mutable {
            if (self->isCancelled()) return;
            if (self->shared->deps.allowed && !self->shared->deps.allowed()) {
                self->finish(Error{ErrorCode::Cancelled, u"Live screen actions were paused or disallowed mid-batch."_s});
                return;
            }
            self->backend->pressKeys(keys, std::move(advance));
        });
    }

    void runMultiClickTarget(const QList<MappedPoint> &mapped, const QList<ClickTarget> &targets, qsizetype idx,
                             int intervalMs, std::function<void(Result<QString>)> advance) {
        if (isCancelled()) return;
        if (shared->deps.allowed && !shared->deps.allowed()) {
            endGesture();
            finish(Error{ErrorCode::Cancelled, u"Live screen actions were paused or disallowed mid-batch."_s});
            return;
        }
        if (idx >= mapped.size()) {
            const std::optional<QPoint> lastPt =
                mapped.isEmpty() ? std::nullopt : std::optional<QPoint>(QPoint(mapped.last().x, mapped.last().y));
            endGesture(lastPt);
            advance(QString());
            return;
        }
        const MappedPoint &pt = mapped.at(idx);
        const ClickTarget &tgt = targets.at(idx);
        movedPointer = true;
        keepPointerAtTarget = false;
        if (shared->deps.takeoverGuard) shared->deps.takeoverGuard->noteSyntheticMove(QPoint(pt.x, pt.y));
        if (shared->deps.onVisualFeedback) shared->deps.onVisualFeedback(QPoint(pt.x, pt.y), u"multi_click"_s);

        const auto self = shared_from_this();
        backend->mouseMoveAbs(
            pt.x, pt.y, pt.screen.width(), pt.screen.height(),
            [self, mapped, targets, idx, intervalMs, pt, tgt, advance = std::move(advance)](Result<QString> moved) mutable {
                if (self->isCancelled()) return;
                if (!moved) {
                    self->endGesture();
                    advance(std::move(moved));
                    return;
                }
                if (self->shared->deps.allowed && !self->shared->deps.allowed()) {
                    self->endGesture();
                    self->finish(Error{ErrorCode::Cancelled, u"Live screen actions were paused or disallowed mid-batch."_s});
                    return;
                }
                if (self->shared->deps.takeoverGuard) {
                    self->shared->deps.takeoverGuard->noteSyntheticMove(QPoint(pt.x, pt.y));
                }
                QTimer::singleShot(
                    self->moveToClickSettleMs(), &self->shared->anchor,
                    [self, mapped, targets, idx, intervalMs, pt, tgt, advance = std::move(advance)]() mutable {
                        if (self->isCancelled()) return;
                        if (self->shared->deps.allowed && !self->shared->deps.allowed()) {
                            self->endGesture();
                            self->finish(Error{ErrorCode::Cancelled,
                                               u"Live screen actions were paused or disallowed mid-batch."_s});
                            return;
                        }
                        if (self->shared->deps.takeoverGuard) {
                            self->shared->deps.takeoverGuard->noteSyntheticMove(QPoint(pt.x, pt.y));
                        }
                        self->backend->mouseClick(
                            tgt.button, tgt.count,
                            [self, mapped, targets, idx, intervalMs,
                             advance = std::move(advance)](Result<QString> clicked) mutable {
                                if (self->isCancelled()) return;
                                if (!clicked) {
                                    self->endGesture();
                                    advance(std::move(clicked));
                                    return;
                                }
                                if (idx + 1 < mapped.size() && intervalMs > 0) {
                                    QTimer::singleShot(intervalMs, &self->shared->anchor,
                                                       [self, mapped, targets, next = idx + 1, intervalMs,
                                                        advance = std::move(advance)]() mutable {
                                                           self->runMultiClickTarget(mapped, targets, next, intervalMs,
                                                                                     std::move(advance));
                                                       });
                                    return;
                                }
                                self->runMultiClickTarget(mapped, targets, idx + 1, intervalMs, std::move(advance));
                            });
                    });
            });
    }

    void runStep(qsizetype index) {
        if (isCancelled()) return;
        if (shared->deps.allowed && !shared->deps.allowed()) {
            finish(Error{ErrorCode::Cancelled, u"Live screen actions were paused or disallowed mid-batch."_s});
            return;
        }
        if (index >= steps.size()) {
            completeBatch();
            return;
        }

        const ActionStep &step = steps.at(index);
        const auto self = shared_from_this();
        const auto advance = [self, index, step](Result<QString> res) {
            if (self->isCancelled()) return;
            if (!res) {
                self->finish(Error{res.error().code,
                                   u"Step %1 (%2) failed: %3"_s.arg(index + 1).arg(step.op, res.error().message)});
                return;
            }
            self->stepLog.append(summarizeStep(step));
            const int paceMs = [&self]() {
                if (!self->shared->deps.actionSpeed) return 0;
                const QString speed = self->shared->deps.actionSpeed().trimmed().toLower();
                if (speed == u"deliberate"_s) return 140;
                if (speed == u"balanced"_s) return 35;
                return 0;
            }();
            if (paceMs > 0 && index + 1 < self->steps.size()) {
                QTimer::singleShot(paceMs, &self->shared->anchor, [self, next = index + 1] {
                    self->runStep(next);
                });
                return;
            }
            self->runStep(index + 1);
        };

        const std::optional<ScreenFrame> latest =
            shared->deps.screenStream ? shared->deps.screenStream->latestFrame() : std::nullopt;

        if (step.op == u"wait"_s) {
            QTimer::singleShot(step.ms, &shared->anchor, [self, advance] {
                if (self->isCancelled()) return;
                advance(QString());
            });
            return;
        }

        if (step.op == u"wait_stable"_s) {
            if (!shared->deps.screenStream || !shared->deps.screenStream->isRunning()) {
                QTimer::singleShot(std::min(step.ms, 180), &shared->anchor, [self, advance] {
                    if (self->isCancelled()) return;
                    advance(QString());
                });
                return;
            }
            auto timer = std::make_shared<QElapsedTimer>();
            timer->start();
            const quint64 initialSeq = latest ? latest->sequence : 0;
            auto lastSeenSeq = std::make_shared<quint64>(initialSeq);
            auto lastChangeAtMs = std::make_shared<qint64>(0);
            auto settled = std::make_shared<bool>(false);
            auto finishStable = [self, settled, advance]() mutable {
                if (*settled) return;
                *settled = true;
                if (self->activeStableConn) {
                    QObject::disconnect(self->activeStableConn);
                    self->activeStableConn = {};
                }
                if (!self->isCancelled()) advance(QString());
            };
            // Event-driven wake on frameReady eliminates 100 ms polling lag while a 40 ms timer guarantees timeout.
            // Use weak_ptr so cancellation or destruction never leaks BatchRun on shared->anchor.
            std::weak_ptr<BatchRun> weakSelf = self;
            activeStableConn = QObject::connect(
                shared->deps.screenStream, &IScreenStream::frameReady, &shared->anchor,
                [weakSelf, timeoutMs = step.ms, timer, lastSeenSeq, lastChangeAtMs, settled,
                 finishStable](const ScreenFrame &f) mutable {
                    const auto locked = weakSelf.lock();
                    if (!locked || locked->isCancelled() || *settled) {
                        if (locked && locked->activeStableConn) {
                            QObject::disconnect(locked->activeStableConn);
                            locked->activeStableConn = {};
                        }
                        return;
                    }
                    const qint64 elapsed = timer->elapsed();
                    *lastSeenSeq = f.sequence;
                    if (f.changeScore >= kStableChangeThreshold) {
                        *lastChangeAtMs = elapsed;
                        if (elapsed >= timeoutMs) finishStable();
                    } else if (elapsed >= 120) {
                        finishStable();
                    }
                });
            pollStable(step.ms, timer, lastSeenSeq, lastChangeAtMs, settled, finishStable);
            return;
        }

        if (step.op == u"zoom"_s) {
            if (!shared->deps.screenStream) {
                finish(Error{ErrorCode::NotSupported, u"Screen stream is unavailable for zoom inspection."_s});
                return;
            }
            auto runZoomOnFrame = [self, step, advance](const std::optional<ScreenFrame> &baseFrame) mutable {
                if (self->isCancelled()) return;
                const double frameScaleX = (baseFrame && baseFrame->imageSize.width() > 0 && baseFrame->realSize.width() > 0)
                                               ? double(baseFrame->realSize.width()) / double(baseFrame->imageSize.width())
                                               : ((baseFrame && baseFrame->scale > 0.0) ? baseFrame->scale : 1.0);
                const double frameScaleY = (baseFrame && baseFrame->imageSize.height() > 0 && baseFrame->realSize.height() > 0)
                                               ? double(baseFrame->realSize.height()) / double(baseFrame->imageSize.height())
                                               : frameScaleX;

                // Convert space="screen" ROIs into image coordinates before calling cropRegion().
                QRect imageRoi(step.x, step.y, step.w, step.h);
                if (!self->imageSpace) {
                    imageRoi = QRect(int(std::floor(step.x / frameScaleX)),
                                     int(std::floor(step.y / frameScaleY)),
                                     std::max(8, int(std::ceil(step.w / frameScaleX))),
                                     std::max(8, int(std::ceil(step.h / frameScaleY))));
                }

                std::optional<ScreenFrame> crop = self->shared->deps.screenStream->cropRegion(imageRoi);
                if (!crop && baseFrame && !baseFrame->image.isNull()) {
                    const QRect bounded = imageRoi.intersected(baseFrame->image.rect());
                    if (bounded.width() >= 8 && bounded.height() >= 8) {
                        QImage cut = baseFrame->image.copy(bounded);
                        ScreenFrame fb;
                        QBuffer buf(&fb.jpeg);
                        if (buf.open(QIODevice::WriteOnly) && cut.save(&buf, "JPEG", 85)) {
                            fb.image = std::move(cut);
                            fb.imageSize = fb.image.size();
                            fb.cropScreenRect = QRect(int(std::lround(bounded.x() * frameScaleX)),
                                                      int(std::lround(bounded.y() * frameScaleY)),
                                                      std::max(1, int(std::lround(bounded.width() * frameScaleX))),
                                                      std::max(1, int(std::lround(bounded.height() * frameScaleY))));
                            fb.realSize = fb.cropScreenRect.size();
                            fb.scale = frameScaleX;
                            fb.timestampMs = baseFrame->timestampMs;
                            fb.sequence = baseFrame->sequence;
                            fb.privacyRedacted = baseFrame->privacyRedacted;
                            fb.privacyReason = baseFrame->privacyReason;
                            crop = std::move(fb);
                        }
                    }
                }
                if (!crop || crop->jpeg.isEmpty()) {
                    self->finish(Error{ErrorCode::Io, u"Could not crop region (%1,%2 %3x%4) from current live frame."_s
                                                          .arg(step.x).arg(step.y).arg(step.w).arg(step.h)});
                    return;
                }
                // Derive the exact post-clamping screen & full-image rectangles so edge-clipped or HiDPI
                // crops produce zero coordinate drift when mapping crop clicks back to screen/image space.
                QRect screenRoi = crop->cropScreenRect;
                if (!screenRoi.isValid() || screenRoi.isEmpty()) {
                    const QRect clampedImg = (baseFrame && !baseFrame->imageSize.isEmpty())
                                                 ? imageRoi.intersected(QRect(QPoint(0, 0), baseFrame->imageSize))
                                                 : imageRoi;
                    const QRect effImg = clampedImg.isEmpty() ? imageRoi : clampedImg;
                    screenRoi = QRect(int(std::lround(effImg.x() * frameScaleX)),
                                      int(std::lround(effImg.y() * frameScaleY)),
                                      crop->realSize.width() > 0 ? crop->realSize.width()
                                                                 : std::max(1, int(std::lround(effImg.width() * frameScaleX))),
                                      crop->realSize.height() > 0 ? crop->realSize.height()
                                                                  : std::max(1, int(std::lround(effImg.height() * frameScaleY))));
                }
                const double imgOriginX = double(screenRoi.x()) / frameScaleX;
                const double imgOriginY = double(screenRoi.y()) / frameScaleY;
                const double imgSpanW = double(screenRoi.width()) / frameScaleX;
                const double imgSpanH = double(screenRoi.height()) / frameScaleY;
                const double mapImgX = crop->imageSize.width() > 0 ? imgSpanW / double(crop->imageSize.width()) : 1.0;
                const double mapImgY = crop->imageSize.height() > 0 ? imgSpanH / double(crop->imageSize.height()) : 1.0;
                const double mapScrX =
                    crop->imageSize.width() > 0 ? double(screenRoi.width()) / double(crop->imageSize.width()) : 1.0;
                const double mapScrY =
                    crop->imageSize.height() > 0 ? double(screenRoi.height()) / double(crop->imageSize.height()) : 1.0;

                if (self->shared->deps.onVisualFeedback) {
                    self->shared->deps.onVisualFeedback(screenRoi.center(), u"zoom"_s);
                }
                self->zoomNote =
                    u"Zoomed native-resolution crop attached: full-image ROI (%1,%2 %3x%4) -> screen (%5,%6 %7x%8); "
                    "crop JPEG %9x%10 (map crop point (cx,cy) to full image via x=%1 + cx*%11, y=%2 + cy*%12; "
                    "or screen via sx=%5 + cx*%13, sy=%6 + cy*%14)."_s
                        .arg(int(std::lround(imgOriginX)))
                        .arg(int(std::lround(imgOriginY)))
                        .arg(std::max(1, int(std::lround(imgSpanW))))
                        .arg(std::max(1, int(std::lround(imgSpanH))))
                        .arg(screenRoi.x())
                        .arg(screenRoi.y())
                        .arg(screenRoi.width())
                        .arg(screenRoi.height())
                        .arg(crop->imageSize.width())
                        .arg(crop->imageSize.height())
                        .arg(mapImgX, 0, 'f', 3)
                        .arg(mapImgY, 0, 'f', 3)
                        .arg(mapScrX, 0, 'f', 3)
                        .arg(mapScrY, 0, 'f', 3);
                if (crop->privacyRedacted) {
                    self->zoomNote += u" [Privacy Shield redacted this region]"_s;
                }
                self->zoomedFrame = std::move(crop);
                advance(QString());
            };

            // If earlier steps in this same batch mutated the screen (e.g. [click, zoom]), wait briefly
            // and fetch a fresh post-action frame before cropping so we never zoom a stale pre-click frame.
            if (hadMutatingStep && shared->deps.screenStream->isRunning()) {
                const int settleMs = postActionSettleMs();
                QTimer::singleShot(settleMs, &shared->anchor, [self, runZoomOnFrame = std::move(runZoomOnFrame)]() mutable {
                    if (self->isCancelled() || !self->shared->deps.screenStream) return;
                    self->shared->deps.screenStream->requestFreshFrame(
                        [self, runZoomOnFrame = std::move(runZoomOnFrame)](Result<ScreenFrame> fresh) mutable {
                            if (self->isCancelled()) return;
                            const std::optional<ScreenFrame> chosen =
                                fresh ? std::optional<ScreenFrame>(fresh.value())
                                      : (self->shared->deps.screenStream ? self->shared->deps.screenStream->latestFrame()
                                                                         : std::nullopt);
                            runZoomOnFrame(chosen);
                        });
                });
                return;
            }
            runZoomOnFrame(latest);
            return;
        }

        // Any mutating input step invalidates an earlier zoom crop so finalizeBatchResult returns the
        // fresh post-action full frame instead of a stale pre-action zoom.
        if (stepRequiresInput(step)) {
            hadMutatingStep = true;
            zoomedFrame.reset();
            zoomNote.clear();
        }

        if (step.op == u"type"_s) {
            // Non-ASCII characters (Urdu, Arabic, emoji, etc.) cannot be typed via US keycodes;
            // automatically route them via clipboard paste (Ctrl+V) so Unicode works seamlessly.
            if (needsClipboardPaste(step.text)) {
                pasteViaClipboard(step.text, advance);
                return;
            }
            backend->typeText(step.text, advance);
            return;
        }

        if (step.op == u"paste"_s) {
            pasteViaClipboard(step.text, advance);
            return;
        }

        if (step.op == u"key"_s) {
            const Result<QList<int>> codes = keymap::parseChord(step.keys);
            if (!codes) {
                finish(codes.error());
                return;
            }
            backend->pressKeys(codes.value(), advance);
            return;
        }

        if (step.op == u"move"_s) {
            movedPointer = true;
            keepPointerAtTarget = true;
            if (step.dx != 0 || step.dy != 0) {
                startGesture();
                backend->mouseMove(step.dx, step.dy, [self, advance](Result<QString> r) {
                    self->endGesture();
                    advance(std::move(r));
                });
                return;
            }
            const Result<MappedPoint> target = mapPoint(step.x, step.y, imageSpace, latest);
            if (!target) {
                finish(target.error());
                return;
            }
            const MappedPoint pt = target.value();
            startGesture();
            if (shared->deps.takeoverGuard) shared->deps.takeoverGuard->noteSyntheticMove(QPoint(pt.x, pt.y));
            if (shared->deps.onVisualFeedback) shared->deps.onVisualFeedback(QPoint(pt.x, pt.y), u"move"_s);
            backend->mouseMoveAbs(pt.x, pt.y, pt.screen.width(), pt.screen.height(), [self, pt, advance](Result<QString> r) {
                self->endGesture(r ? std::optional<QPoint>(QPoint(pt.x, pt.y)) : std::nullopt);
                advance(std::move(r));
            });
            return;
        }

        if (step.op == u"hover"_s) {
            movedPointer = true;
            keepPointerAtTarget = true;
            const Result<MappedPoint> target = mapPoint(step.x, step.y, imageSpace, latest);
            if (!target) {
                finish(target.error());
                return;
            }
            const MappedPoint pt = target.value();
            startGesture();
            if (shared->deps.takeoverGuard) shared->deps.takeoverGuard->noteSyntheticMove(QPoint(pt.x, pt.y));
            if (shared->deps.onVisualFeedback) shared->deps.onVisualFeedback(QPoint(pt.x, pt.y), u"hover"_s);
            backend->mouseMoveAbs(pt.x, pt.y, pt.screen.width(), pt.screen.height(), [self, pt, ms = step.ms, advance](Result<QString> r) {
                if (self->isCancelled()) return;
                self->endGesture(r ? std::optional<QPoint>(QPoint(pt.x, pt.y)) : std::nullopt);
                if (!r) {
                    advance(std::move(r));
                    return;
                }
                if (ms <= 0) {
                    advance(QString());
                    return;
                }
                QTimer::singleShot(ms, &self->shared->anchor, [self, advance] {
                    if (self->isCancelled()) return;
                    advance(QString());
                });
            });
            return;
        }

        if (step.op == u"click"_s || step.op == u"double_click"_s || step.op == u"right_click"_s) {
            const int button = step.op == u"right_click"_s ? 2 : step.button;
            const int count = qBound(1, step.count, 3);
            if (step.x < 0 || step.y < 0) {
                backend->mouseClick(button, count, advance);
                return;
            }
            const Result<MappedPoint> target = mapPoint(step.x, step.y, imageSpace, latest);
            if (!target) {
                finish(target.error());
                return;
            }
            const MappedPoint pt = target.value();
            movedPointer = true;
            keepPointerAtTarget = false;
            startGesture();
            if (shared->deps.takeoverGuard) shared->deps.takeoverGuard->noteSyntheticMove(QPoint(pt.x, pt.y));
            if (shared->deps.onVisualFeedback) shared->deps.onVisualFeedback(QPoint(pt.x, pt.y), step.op);
            backend->mouseMoveAbs(pt.x, pt.y, pt.screen.width(), pt.screen.height(),
                                  [self, pt, button, count, advance](Result<QString> moved) {
                if (self->isCancelled()) return;
                if (!moved) {
                    self->endGesture();
                    advance(std::move(moved));
                    return;
                }
                if (self->shared->deps.allowed && !self->shared->deps.allowed()) {
                    self->endGesture();
                    self->finish(Error{ErrorCode::Cancelled, u"Live screen actions were paused or disallowed mid-batch."_s});
                    return;
                }
                if (self->shared->deps.takeoverGuard) {
                    self->shared->deps.takeoverGuard->noteSyntheticMove(QPoint(pt.x, pt.y));
                }
                // Brief hover settle so Wayland/Chromium/Canva deliver wl_pointer::enter & hit-test before press.
                QTimer::singleShot(self->moveToClickSettleMs(), &self->shared->anchor, [self, pt, button, count, advance] {
                    if (self->isCancelled()) return;
                    if (self->shared->deps.allowed && !self->shared->deps.allowed()) {
                        self->endGesture();
                        self->finish(Error{ErrorCode::Cancelled,
                                           u"Live screen actions were paused or disallowed mid-batch."_s});
                        return;
                    }
                    if (self->shared->deps.takeoverGuard) {
                        self->shared->deps.takeoverGuard->noteSyntheticMove(QPoint(pt.x, pt.y));
                    }
                    self->backend->mouseClick(button, count, [self, pt, advance](Result<QString> clicked) {
                        self->endGesture(clicked ? std::optional<QPoint>(QPoint(pt.x, pt.y)) : std::nullopt);
                        advance(std::move(clicked));
                    });
                });
            });
            return;
        }

        if (step.op == u"multi_click"_s) {
            QList<MappedPoint> mapped;
            mapped.reserve(step.targets.size());
            for (qsizetype i = 0; i < step.targets.size(); ++i) {
                const ClickTarget &tgt = step.targets.at(i);
                const Result<MappedPoint> pt = mapPoint(tgt.x, tgt.y, imageSpace, latest);
                if (!pt) {
                    finish(pt.error());
                    return;
                }
                mapped.append(pt.value());
            }
            // Project ALL target AI virtual cursors simultaneously on the overlay before bursting clicks.
            if (shared->deps.onMultiCursor) {
                for (qsizetype i = 0; i < mapped.size(); ++i) {
                    shared->deps.onMultiCursor(int(i + 1), QPoint(mapped.at(i).x, mapped.at(i).y),
                                               step.targets.at(i).label);
                }
            }
            startGesture();
            runMultiClickTarget(mapped, step.targets, 0, step.ms, advance);
            return;
        }

        if (step.op == u"drag"_s) {
            const Result<MappedPoint> from = mapPoint(step.x, step.y, imageSpace, latest);
            if (!from) {
                finish(from.error());
                return;
            }
            const Result<MappedPoint> to = mapPoint(step.toX, step.toY, imageSpace, latest);
            if (!to) {
                finish(to.error());
                return;
            }
            const MappedPoint f = from.value();
            const MappedPoint t = to.value();
            movedPointer = true;
            keepPointerAtTarget = false;
            startGesture();
            if (shared->deps.takeoverGuard) {
                shared->deps.takeoverGuard->noteSyntheticMove(QPoint(f.x, f.y));
            }
            if (shared->deps.onVisualFeedback) {
                shared->deps.onVisualFeedback(QPoint(f.x, f.y), u"drag_start"_s);
                shared->deps.onVisualFeedback(QPoint(t.x, t.y), u"drag_end"_s);
            }
            backend->mouseDrag(f.x, f.y, t.x, t.y, t.screen.width(), t.screen.height(), step.button,
                               [self, t, advance](Result<QString> dragged) {
                self->endGesture(dragged ? std::optional<QPoint>(QPoint(t.x, t.y)) : std::nullopt);
                advance(std::move(dragged));
            });
            return;
        }

        if (step.op == u"scroll"_s) {
            if (step.x < 0 || step.y < 0) {
                backend->mouseScroll(step.dx, step.dy, advance);
                return;
            }
            const Result<MappedPoint> target = mapPoint(step.x, step.y, imageSpace, latest);
            if (!target) {
                finish(target.error());
                return;
            }
            const MappedPoint pt = target.value();
            movedPointer = true;
            keepPointerAtTarget = false;
            startGesture();
            if (shared->deps.takeoverGuard) shared->deps.takeoverGuard->noteSyntheticMove(QPoint(pt.x, pt.y));
            if (shared->deps.onVisualFeedback) shared->deps.onVisualFeedback(QPoint(pt.x, pt.y), u"scroll"_s);
            backend->mouseMoveAbs(pt.x, pt.y, pt.screen.width(), pt.screen.height(),
                                  [self, pt, dx = step.dx, dy = step.dy, advance](Result<QString> moved) {
                if (self->isCancelled()) return;
                if (!moved) {
                    self->endGesture();
                    advance(std::move(moved));
                    return;
                }
                if (self->shared->deps.allowed && !self->shared->deps.allowed()) {
                    self->endGesture();
                    self->finish(Error{ErrorCode::Cancelled, u"Live screen actions were paused or disallowed mid-batch."_s});
                    return;
                }
                if (self->shared->deps.takeoverGuard) {
                    self->shared->deps.takeoverGuard->noteSyntheticMove(QPoint(pt.x, pt.y));
                }
                QTimer::singleShot(self->moveToScrollSettleMs(), &self->shared->anchor, [self, pt, dx, dy, advance] {
                    if (self->isCancelled()) return;
                    if (self->shared->deps.allowed && !self->shared->deps.allowed()) {
                        self->endGesture();
                        self->finish(Error{ErrorCode::Cancelled,
                                           u"Live screen actions were paused or disallowed mid-batch."_s});
                        return;
                    }
                    self->backend->mouseScroll(dx, dy, [self, pt, advance](Result<QString> scrolled) {
                        self->endGesture(scrolled ? std::optional<QPoint>(QPoint(pt.x, pt.y)) : std::nullopt);
                        advance(std::move(scrolled));
                    });
                });
            });
            return;
        }

        finish(Error{ErrorCode::InvalidArgument, u"Unsupported action op \"%1\"."_s.arg(step.op)});
    }

    void pollStable(int timeoutMs, const std::shared_ptr<QElapsedTimer> &timer,
                    const std::shared_ptr<quint64> &lastSeenSeq,
                    const std::shared_ptr<qint64> &lastChangeAtMs,
                    const std::shared_ptr<bool> &settled,
                    std::function<void()> finishStable) {
        if (*settled) return;
        if (isCancelled()) {
            finishStable();
            return;
        }
        const qint64 elapsed = timer->elapsed();
        if (elapsed >= timeoutMs) {
            finishStable();
            return;
        }
        if (shared->deps.screenStream) {
            if (const std::optional<ScreenFrame> f = shared->deps.screenStream->latestFrame()) {
                if (f->sequence != *lastSeenSeq) {
                    *lastSeenSeq = f->sequence;
                    if (f->changeScore >= kStableChangeThreshold) {
                        *lastChangeAtMs = elapsed;
                    } else if (elapsed >= 120) {
                        finishStable();
                        return;
                    }
                } else if (elapsed - *lastChangeAtMs >= 160) {
                    finishStable();
                    return;
                }
            }
        }
        const auto self = shared_from_this();
        QTimer::singleShot(kStablePollMs, &shared->anchor,
                           [self, timeoutMs, timer, lastSeenSeq, lastChangeAtMs, settled,
                            finishStable = std::move(finishStable)]() mutable {
            self->pollStable(timeoutMs, timer, lastSeenSeq, lastChangeAtMs, settled, std::move(finishStable));
        });
    }

    void completeBatch() {
        if (isCancelled()) return;
        const auto self = shared_from_this();
        // Skydive parked-cursor feel: restore the user's real physical pointer back where they left it
        // once our batch finishes (while Nexa's glowing AI cursor(s) remain over what Nexa clicked).
        const bool shouldPark = movedPointer && !keepPointerAtTarget && savedUserPointer.has_value()
                                && savedPointerScreen.isValid() && backend != nullptr
                                && shared->deps.parkUserCursor && shared->deps.parkUserCursor();
        if (shouldPark) {
            const QPoint parked = *savedUserPointer;
            const QSize scr = savedPointerScreen;
            savedUserPointer.reset();
            // Keep synthetic gesture active across the short click-settle dwell + park return so
            // target web apps finish handling clicks and MouseTakeoverGuard never self-pauses.
            startGesture();
            QTimer::singleShot(60, &shared->anchor, [self, parked, scr] {
                if (self->isCancelled()) return;
                if (self->shared->deps.takeoverGuard) self->shared->deps.takeoverGuard->noteSyntheticMove(parked);
                self->backend->mouseMoveAbs(parked.x(), parked.y(), scr.width(), scr.height(),
                                            [self, parked](Result<QString> r) {
                                                self->endGesture(r ? std::optional<QPoint>(parked) : std::nullopt);
                                                self->finalizeBatchResult();
                                            });
            });
            return;
        }
        finalizeBatchResult();
    }

    void finalizeBatchResult() {
        if (isCancelled()) return;
        actionsFinishedMs = batchClock.elapsed();
        const QString summary = u"Executed %1 %2: %3."_s
                                    .arg(stepLog.size())
                                    .arg(stepLog.size() == 1 ? u"action"_s : u"actions"_s, stepLog.join(u", "_s));

        const auto self = shared_from_this();
        const auto attachA11yAndFinish = [self](QString textOut, std::optional<ImageAttachment> imageOut,
                                                double visualDiffScore = -1.0) {
            if (self->isCancelled()) return;
            if (self->shared->deps.onBatchMetrics) {
                const qint64 totalMs = self->batchClock.elapsed();
                const qint64 settleMs = std::max<qint64>(0, totalMs - self->actionsFinishedMs);
                self->shared->deps.onBatchMetrics(totalMs, settleMs, visualDiffScore);
            }
            if (!self->includeA11y || !self->shared->deps.screenReader || !self->shared->deps.screenReader->isAvailable()) {
                self->finish(ToolResult{std::move(textOut), std::move(imageOut)});
                return;
            }
            OutlineOptions opts;
            opts.scope = u"active"_s;
            opts.maxLines = kCompactA11yMaxLines;
            opts.maxChars = kCompactA11yMaxChars;
            IScreenReader *reader = self->shared->deps.screenReader;
            reader->appsForScope(opts.scope, [self, reader, opts, textOut = std::move(textOut),
                                              imageOut = std::move(imageOut)](Result<QList<AtspiApp>> apps) mutable {
                if (self->isCancelled()) return;
                if (!apps) {
                    self->finish(ToolResult{std::move(textOut), std::move(imageOut)});
                    return;
                }
                QList<IScreenReader::TextRequest> wanted;
                buildScreenOutline(apps.value(), opts, [&wanted](const atspi::NodeRef &ref, int maxChars, bool fromEnd) {
                    wanted.append({ref, maxChars, fromEnd});
                    return QString();
                });
                reader->texts(wanted, [self, opts, apps = apps.value(), textOut = std::move(textOut),
                                       imageOut = std::move(imageOut)](QHash<atspi::NodeRef, QString> texts) mutable {
                    if (self->isCancelled()) return;
                    const ScreenOutline outline = buildScreenOutline(
                        apps, opts, [&texts](const atspi::NodeRef &ref, int, bool) { return texts.value(ref); });
                    if (!outline.text.trimmed().isEmpty()) {
                        textOut += u"\nActive window outline:\n"_s + outline.text;
                    }
                    self->finish(ToolResult{std::move(textOut), std::move(imageOut)});
                });
            });
        };

        // If the batch included a high-resolution op="zoom" step, return that crisp crop immediately (0 ms settle).
        if (zoomedFrame && !zoomedFrame->jpeg.isEmpty()) {
            const QString desc = zoomNote.isEmpty() ? summary : (summary + u"\n"_s + zoomNote);
            attachA11yAndFinish(desc, ImageAttachment{zoomedFrame->jpeg, u"image/jpeg"_s}, 1.0);
            return;
        }

        if (!returnFrame || !shared->deps.screenStream) {
            attachA11yAndFinish(summary, std::nullopt);
            return;
        }

        // Speed-aware tight post-action paint settle (45 ms fast / 75 ms balanced / 130 ms deliberate),
        // skipping settle when the batch already ended with wait / wait_stable.
        const bool alreadyWaited = !steps.isEmpty()
                                   && (steps.constLast().op == u"wait"_s || steps.constLast().op == u"wait_stable"_s);
        const int settleMs = (alreadyWaited || !shared->deps.screenStream->isRunning()) ? 0 : postActionSettleMs();
        auto fetchPostFrame = [self, summary, attachA11yAndFinish]() mutable {
            if (self->isCancelled() || !self->shared->deps.screenStream) return;
            self->shared->deps.screenStream->requestFreshFrame(
                [self, summary, attachA11yAndFinish](Result<ScreenFrame> fresh) mutable {
                    if (self->isCancelled()) return;
                    std::optional<ScreenFrame> chosen;
                    if (fresh && !fresh.value().jpeg.isEmpty()) {
                        chosen = std::move(fresh.value());
                    } else if (self->shared->deps.screenStream) {
                        if (std::optional<ScreenFrame> cached = self->shared->deps.screenStream->latestFrame();
                            cached && !cached->jpeg.isEmpty()) {
                            chosen = std::move(cached);
                        }
                    }
                    if (chosen) {
                        QString desc =
                            summary
                            + u"\nPost-action frame attached: %1x%2 JPEG; 1 image pixel = %3 screen pixels (screen %4x%5)."_s
                                  .arg(chosen->imageSize.width())
                                  .arg(chosen->imageSize.height())
                                  .arg(chosen->scale, 0, 'f', 2)
                                  .arg(chosen->realSize.width())
                                  .arg(chosen->realSize.height());
                        double visualDiffScore = -1.0;
                        if (!self->preActionImage.isNull() && !chosen->image.isNull()) {
                            const FrameDiff diff = computeFrameDiff(self->preActionImage, chosen->image);
                            visualDiffScore = diff.changeScore;
                            if (diff.changeScore >= 0.002) {
                                desc += u"\nVisual diff: %1% changed (dirty rect %2,%3 %4x%5)."_s
                                            .arg(diff.changeScore * 100.0, 0, 'f', 1)
                                            .arg(diff.dirtyRect.x())
                                            .arg(diff.dirtyRect.y())
                                            .arg(diff.dirtyRect.width())
                                            .arg(diff.dirtyRect.height());
                            } else {
                                desc += u"\nVisual diff: 0.0% (no visible screen change — check target coordinates or window focus)."_s;
                            }
                        }
                        attachA11yAndFinish(desc, ImageAttachment{chosen->jpeg, u"image/jpeg"_s}, visualDiffScore);
                    } else {
                        attachA11yAndFinish(summary, std::nullopt);
                    }
                });
        };
        if (settleMs > 0) {
            QTimer::singleShot(settleMs, &shared->anchor, std::move(fetchPostFrame));
        } else {
            fetchPostFrame();
        }
    }
};

} // namespace

Result<QList<ActionStep>> parseActionBatch(const QJsonObject &arguments) {
    const std::optional<QJsonArray> maybeArr = extractActionsArray(arguments.value(u"actions"_s));
    if (!maybeArr) {
        return Error{ErrorCode::InvalidArgument, u"Missing \"actions\" array."_s};
    }
    const QJsonArray arr = *maybeArr;
    if (arr.isEmpty()) {
        return Error{ErrorCode::InvalidArgument, u"\"actions\" must contain at least 1 step."_s};
    }
    if (arr.size() > kMaxBatchSteps) {
        return Error{ErrorCode::InvalidArgument,
                     u"\"actions\" has %1 steps; at most %2 steps are allowed per batch."_s
                         .arg(arr.size()).arg(kMaxBatchSteps)};
    }

    QList<ActionStep> out;
    out.reserve(arr.size());

    for (qsizetype i = 0; i < arr.size(); ++i) {
        const int idx = int(i);
        if (!arr.at(i).isObject()) {
            return Error{ErrorCode::InvalidArgument, u"Step %1 must be a JSON object."_s.arg(idx + 1)};
        }
        const QJsonObject obj = arr.at(i).toObject();
        const QString op = obj.value(u"op"_s).toString().trimmed().toLower();
        if (op.isEmpty()) {
            return Error{ErrorCode::InvalidArgument, u"Step %1 is missing \"op\"."_s.arg(idx + 1)};
        }

        ActionStep step;
        step.op = op;

        if (op == u"move"_s) {
            const std::optional<int> x = intArg(obj, u"x"_s);
            const std::optional<int> y = intArg(obj, u"y"_s);
            const std::optional<int> dx = intArg(obj, u"dx"_s);
            const std::optional<int> dy = intArg(obj, u"dy"_s);
            if (x.has_value() || y.has_value()) {
                if (!x || !y) {
                    return Error{ErrorCode::InvalidArgument, u"Step %1 (move): provide both \"x\" and \"y\"."_s.arg(idx + 1)};
                }
                if (const Result<void> vx = validateCoord(*x, u"x"_s, idx); !vx) return vx.error();
                if (const Result<void> vy = validateCoord(*y, u"y"_s, idx); !vy) return vy.error();
                step.x = *x;
                step.y = *y;
            } else if (dx.has_value() || dy.has_value()) {
                const int ddx = dx.value_or(0);
                const int ddy = dy.value_or(0);
                if (ddx == 0 && ddy == 0) {
                    return Error{ErrorCode::InvalidArgument, u"Step %1 (move): dx and dy cannot both be 0."_s.arg(idx + 1)};
                }
                if (std::abs(ddx) > kMaxRelMove || std::abs(ddy) > kMaxRelMove) {
                    return Error{ErrorCode::InvalidArgument,
                                 u"Step %1 (move): dx/dy must be within +/-%2."_s.arg(idx + 1).arg(kMaxRelMove)};
                }
                step.dx = ddx;
                step.dy = ddy;
            } else {
                return Error{ErrorCode::InvalidArgument,
                             u"Step %1 (move): provide \"x\" and \"y\" (or \"dx\"/\"dy\")."_s.arg(idx + 1)};
            }
        } else if (op == u"click"_s || op == u"double_click"_s || op == u"right_click"_s) {
            const bool hasX = obj.contains(u"x"_s);
            const bool hasY = obj.contains(u"y"_s);
            if (hasX || hasY) {
                const std::optional<int> x = intArg(obj, u"x"_s);
                const std::optional<int> y = intArg(obj, u"y"_s);
                if (!x || !y) {
                    return Error{ErrorCode::InvalidArgument,
                                 u"Step %1 (%2): provide valid integer \"x\" and \"y\"."_s.arg(idx + 1).arg(op)};
                }
                if (const Result<void> vx = validateCoord(*x, u"x"_s, idx); !vx) return vx.error();
                if (const Result<void> vy = validateCoord(*y, u"y"_s, idx); !vy) return vy.error();
                step.x = *x;
                step.y = *y;
            } else {
                step.x = -1;
                step.y = -1;
            }
            step.label = obj.value(u"label"_s).toString().trimmed();
            step.count = qBound(1, intArg(obj, u"count"_s).value_or(op == u"double_click"_s ? 2 : 1), 3);
            if (op == u"right_click"_s) {
                step.button = 2;
            } else {
                const Result<int> btn = parseButton(obj, 1, idx);
                if (!btn) return btn.error();
                step.button = btn.value();
            }
        } else if (op == u"multi_click"_s) {
            const QJsonValue rawTargets = obj.value(u"targets"_s);
            if (!rawTargets.isArray() || rawTargets.toArray().isEmpty()) {
                return Error{ErrorCode::InvalidArgument,
                             u"Step %1 (multi_click): \"targets\" must be a non-empty array of {x, y} points."_s.arg(idx + 1)};
            }
            const QJsonArray tArr = rawTargets.toArray();
            if (tArr.size() > kMaxMultiClickTargets) {
                return Error{ErrorCode::InvalidArgument,
                             u"Step %1 (multi_click): at most %2 targets allowed (got %3)."_s
                                 .arg(idx + 1).arg(kMaxMultiClickTargets).arg(tArr.size())};
            }
            const Result<int> defaultBtn = parseButton(obj, 1, idx);
            if (!defaultBtn) return defaultBtn.error();
            const int defaultCount = qBound(1, intArg(obj, u"count"_s).value_or(1), 3);
            step.ms = qBound(0, intArg(obj, u"interval_ms"_s).value_or(kDefaultMultiClickIntervalMs), 1000);
            step.targets.reserve(tArr.size());
            for (qsizetype tIdx = 0; tIdx < tArr.size(); ++tIdx) {
                if (!tArr.at(tIdx).isObject()) {
                    return Error{ErrorCode::InvalidArgument,
                                 u"Step %1 (multi_click): target %2 must be an object with \"x\" and \"y\"."_s
                                     .arg(idx + 1).arg(tIdx + 1)};
                }
                const QJsonObject tObj = tArr.at(tIdx).toObject();
                const std::optional<int> x = intArg(tObj, u"x"_s);
                const std::optional<int> y = intArg(tObj, u"y"_s);
                if (!x || !y) {
                    return Error{ErrorCode::InvalidArgument,
                                 u"Step %1 (multi_click): target %2 requires integer \"x\" and \"y\"."_s
                                     .arg(idx + 1).arg(tIdx + 1)};
                }
                if (const Result<void> vx = validateCoord(*x, u"x"_s, idx); !vx) return vx.error();
                if (const Result<void> vy = validateCoord(*y, u"y"_s, idx); !vy) return vy.error();
                const Result<int> btn = parseButton(tObj, defaultBtn.value(), idx);
                if (!btn) return btn.error();
                step.targets.append(ClickTarget{
                    .x = *x,
                    .y = *y,
                    .label = tObj.value(u"label"_s).toString().trimmed(),
                    .button = btn.value(),
                    .count = qBound(1, intArg(tObj, u"count"_s).value_or(defaultCount), 3),
                });
            }
        } else if (op == u"drag"_s) {
            const std::optional<int> x = intArg(obj, u"x"_s);
            const std::optional<int> y = intArg(obj, u"y"_s);
            const std::optional<int> toX = obj.contains(u"to_x"_s) ? intArg(obj, u"to_x"_s) : intArg(obj, u"toX"_s);
            const std::optional<int> toY = obj.contains(u"to_y"_s) ? intArg(obj, u"to_y"_s) : intArg(obj, u"toY"_s);
            if (!x || !y || !toX || !toY) {
                return Error{ErrorCode::InvalidArgument,
                             u"Step %1 (drag): provide \"x\", \"y\", \"to_x\", and \"to_y\"."_s.arg(idx + 1)};
            }
            if (const Result<void> vx = validateCoord(*x, u"x"_s, idx); !vx) return vx.error();
            if (const Result<void> vy = validateCoord(*y, u"y"_s, idx); !vy) return vy.error();
            if (const Result<void> vtx = validateCoord(*toX, u"to_x"_s, idx); !vtx) return vtx.error();
            if (const Result<void> vty = validateCoord(*toY, u"to_y"_s, idx); !vty) return vty.error();
            const Result<int> btn = parseButton(obj, 1, idx);
            if (!btn) return btn.error();
            step.x = *x;
            step.y = *y;
            step.toX = *toX;
            step.toY = *toY;
            step.button = btn.value();
        } else if (op == u"hover"_s) {
            const std::optional<int> x = intArg(obj, u"x"_s);
            const std::optional<int> y = intArg(obj, u"y"_s);
            if (!x || !y) {
                return Error{ErrorCode::InvalidArgument, u"Step %1 (hover): provide \"x\" and \"y\"."_s.arg(idx + 1)};
            }
            if (const Result<void> vx = validateCoord(*x, u"x"_s, idx); !vx) return vx.error();
            if (const Result<void> vy = validateCoord(*y, u"y"_s, idx); !vy) return vy.error();
            step.x = *x;
            step.y = *y;
            if (obj.contains(u"ms"_s)) {
                const std::optional<int> ms = intArg(obj, u"ms"_s);
                if (!ms || *ms < 0 || *ms > kMaxHoverMs) {
                    return Error{ErrorCode::InvalidArgument,
                                 u"Step %1 (hover): \"ms\" must be between 0 and %2."_s.arg(idx + 1).arg(kMaxHoverMs)};
                }
                step.ms = *ms;
            } else {
                step.ms = kDefaultHoverMs;
            }
        } else if (op == u"type"_s || op == u"paste"_s) {
            const Result<QString> textVal = requiredText(obj, u"text"_s);
            if (!textVal) {
                return Error{ErrorCode::InvalidArgument, u"Step %1 (%2): missing \"text\"."_s.arg(idx + 1).arg(op)};
            }
            if (textVal.value().size() > kMaxTypedChars) {
                return Error{ErrorCode::InvalidArgument,
                             u"Step %1 (%2): text has %3 characters; maximum is %4."_s
                                 .arg(idx + 1).arg(op).arg(textVal.value().size()).arg(kMaxTypedChars)};
            }
            step.text = textVal.value();
        } else if (op == u"key"_s) {
            const QString chord = parseKeysString(obj);
            if (chord.isEmpty()) {
                return Error{ErrorCode::InvalidArgument, u"Step %1 (key): missing \"keys\"."_s.arg(idx + 1)};
            }
            const Result<QList<int>> parsed = keymap::parseChord(chord);
            if (!parsed) {
                return Error{ErrorCode::InvalidArgument,
                             u"Step %1 (key): %2"_s.arg(idx + 1).arg(parsed.error().message)};
            }
            step.keys = chord;
        } else if (op == u"scroll"_s) {
            const int dx = intArg(obj, u"dx"_s).value_or(0);
            const int dy = intArg(obj, u"dy"_s).value_or(0);
            if (dx == 0 && dy == 0) {
                return Error{ErrorCode::InvalidArgument,
                             u"Step %1 (scroll): provide non-zero \"dx\" or \"dy\"."_s.arg(idx + 1)};
            }
            if (std::abs(dx) > kMaxScrollSteps || std::abs(dy) > kMaxScrollSteps) {
                return Error{ErrorCode::InvalidArgument,
                             u"Step %1 (scroll): dx/dy must be within +/-%2."_s.arg(idx + 1).arg(kMaxScrollSteps)};
            }
            step.dx = dx;
            step.dy = dy;
            if (obj.contains(u"x"_s) || obj.contains(u"y"_s)) {
                const std::optional<int> x = intArg(obj, u"x"_s);
                const std::optional<int> y = intArg(obj, u"y"_s);
                if (!x || !y) {
                    return Error{ErrorCode::InvalidArgument,
                                 u"Step %1 (scroll): provide both \"x\" and \"y\" when specifying coordinates."_s.arg(idx + 1)};
                }
                if (const Result<void> vx = validateCoord(*x, u"x"_s, idx); !vx) return vx.error();
                if (const Result<void> vy = validateCoord(*y, u"y"_s, idx); !vy) return vy.error();
                step.x = *x;
                step.y = *y;
            } else {
                step.x = -1;
                step.y = -1;
            }
        } else if (op == u"wait"_s) {
            const std::optional<int> ms = intArg(obj, u"ms"_s);
            if (!ms || *ms < 1 || *ms > kMaxWaitMs) {
                return Error{ErrorCode::InvalidArgument,
                             u"Step %1 (wait): \"ms\" must be between 1 and %2."_s.arg(idx + 1).arg(kMaxWaitMs)};
            }
            step.ms = *ms;
        } else if (op == u"wait_stable"_s) {
            if (obj.contains(u"ms"_s)) {
                const std::optional<int> ms = intArg(obj, u"ms"_s);
                if (!ms || *ms < kMinWaitStableMs || *ms > kMaxWaitMs) {
                    return Error{ErrorCode::InvalidArgument,
                                 u"Step %1 (wait_stable): \"ms\" must be between %2 and %3."_s
                                     .arg(idx + 1).arg(kMinWaitStableMs).arg(kMaxWaitMs)};
                }
                step.ms = *ms;
            } else {
                step.ms = kDefaultWaitStableMs;
            }
        } else if (op == u"zoom"_s) {
            const std::optional<int> x = intArg(obj, u"x"_s);
            const std::optional<int> y = intArg(obj, u"y"_s);
            const std::optional<int> w = intArg(obj, u"w"_s);
            const std::optional<int> h = intArg(obj, u"h"_s);
            if (!x || !y || !w || !h) {
                return Error{ErrorCode::InvalidArgument,
                             u"Step %1 (zoom): provide integer \"x\", \"y\", \"w\", and \"h\"."_s.arg(idx + 1)};
            }
            if (const Result<void> vx = validateCoord(*x, u"x"_s, idx); !vx) return vx.error();
            if (const Result<void> vy = validateCoord(*y, u"y"_s, idx); !vy) return vy.error();
            if (*w < kMinZoomExtent || *w > kMaxCoord || *h < kMinZoomExtent || *h > kMaxCoord) {
                return Error{ErrorCode::InvalidArgument,
                             u"Step %1 (zoom): \"w\" and \"h\" must be between %2 and %3."_s
                                 .arg(idx + 1).arg(kMinZoomExtent).arg(kMaxCoord)};
            }
            step.x = *x;
            step.y = *y;
            step.w = *w;
            step.h = *h;
        } else {
            return Error{ErrorCode::InvalidArgument,
                         u"Step %1: unknown op \"%2\". Supported: move, click, double_click, right_click, multi_click, "
                         "drag, hover, type, paste, key, scroll, wait, wait_stable, zoom."_s.arg(idx + 1).arg(op)};
        }

        out.append(std::move(step));
    }

    return out;
}

void registerFastActionTools(ToolRegistry &registry, FastActionDeps deps) {
    auto shared = std::make_shared<SharedState>();
    shared->deps = std::move(deps);

    const QJsonObject targetItemSchema = schema::object(
        {{u"x"_s, schema::integer(u"Target X"_s, 0, kMaxCoord)},
         {u"y"_s, schema::integer(u"Target Y"_s, 0, kMaxCoord)},
         {u"label"_s, schema::string(u"Optional label shown on this AI cursor"_s)},
         {u"button"_s, schema::choice(u"Mouse button"_s, {u"left"_s, u"right"_s, u"middle"_s})},
         {u"count"_s, schema::integer(u"Click count (1..3)"_s, 1, 3)}},
        {u"x"_s, u"y"_s});
    const QJsonObject stepProperties{
        {u"op"_s, schema::choice(u"Action operation"_s,
                                 {u"move"_s, u"click"_s, u"double_click"_s, u"right_click"_s, u"multi_click"_s,
                                  u"drag"_s, u"hover"_s, u"type"_s, u"paste"_s, u"key"_s, u"scroll"_s,
                                  u"wait"_s, u"wait_stable"_s, u"zoom"_s})},
        {u"x"_s, schema::integer(u"Horizontal position"_s, 0, kMaxCoord)},
        {u"y"_s, schema::integer(u"Vertical position"_s, 0, kMaxCoord)},
        {u"w"_s, schema::integer(u"Zoom crop width in image coordinates (op=zoom)"_s, kMinZoomExtent, kMaxCoord)},
        {u"h"_s, schema::integer(u"Zoom crop height in image coordinates (op=zoom)"_s, kMinZoomExtent, kMaxCoord)},
        {u"to_x"_s, schema::integer(u"Drag destination X"_s, 0, kMaxCoord)},
        {u"to_y"_s, schema::integer(u"Drag destination Y"_s, 0, kMaxCoord)},
        {u"dx"_s, schema::integer(u"Relative X delta or horizontal scroll steps"_s, -kMaxRelMove, kMaxRelMove)},
        {u"dy"_s, schema::integer(u"Relative Y delta or vertical scroll steps"_s, -kMaxRelMove, kMaxRelMove)},
        {u"text"_s, schema::string(u"Text to type or paste (op=type/paste; Unicode/Urdu auto-pastes cleanly)"_s)},
        {u"keys"_s, schema::string(u"Key or chord such as ctrl+s, enter, alt+tab (op=key)"_s)},
        {u"ms"_s, schema::integer(u"Duration or timeout in milliseconds"_s, 0, kMaxWaitMs)},
        {u"interval_ms"_s, schema::integer(u"Spacing in ms between multi_click targets (default 15)"_s, 0, 1000)},
        {u"targets"_s, QJsonObject{{u"type"_s, u"array"_s},
                                   {u"description"_s, u"Array of {x, y, label?} points for op=multi_click (shows simultaneous numbered AI cursors)"_s},
                                   {u"items"_s, targetItemSchema}}},
        {u"button"_s, schema::choice(u"Mouse button (default left)"_s, {u"left"_s, u"right"_s, u"middle"_s})},
        {u"count"_s, schema::integer(u"Click count for click/multi_click (1..3, e.g. 3 for triple-click)"_s, 1, 3)},
        {u"label"_s, schema::string(u"Optional visible label of target element (for live safety review & cursor tag)"_s)},
    };
    const QJsonObject actionsSchema{
        {u"type"_s, u"array"_s},
        {u"description"_s, u"Ordered list of 1 to 20 GUI steps to execute rapidly in sequence."_s},
        {u"minItems"_s, 1},
        {u"maxItems"_s, kMaxBatchSteps},
        {u"items"_s, schema::object(stepProperties, {u"op"_s})},
    };

    ToolSpec spec{
        u"screen_act"_s,
        u"Execute a fast sequential batch of up to 20 desktop GUI actions (move, click, double_click, right_click, "
        "multi_click, drag, hover, type, paste, key, scroll, wait, wait_stable, zoom) in a single turn, and return the "
        "post-action screen frame with automatic visual-diff verification. Use op=\"zoom\" (x,y,w,h) for instant "
        "native-resolution inspection of small icons/cells, multi_click for rapid multi-target clicking with "
        "simultaneous AI cursors, and paste (or type) for Urdu/Unicode or long text. Coordinates default to the latest "
        "screen image space."_s,
        schema::object(
            {{u"actions"_s, actionsSchema},
             {u"space"_s, schema::choice(u"Coordinate space: \"image\" (latest frame, default) or \"screen\""_s,
                                         {u"image"_s, u"screen"_s})},
             {u"return_frame"_s, schema::boolean(u"Attach fresh post-action JPEG frame (default true)"_s)},
             {u"include_a11y"_s, schema::boolean(u"Also append compact active-window accessibility outline (default false)"_s)}},
            {u"actions"_s}),
    };
    spec.mutating = true;
    spec.privileged = true;
    spec.risk = u"controls your pointer and keyboard on screen"_s;

    registry.add(std::make_unique<FunctionTool>(
        spec,
        [shared](const QJsonObject &arguments, ITool::Done done) {
            if (shared->deps.allowed && !shared->deps.allowed()) {
                done(Error{ErrorCode::PermissionDenied,
                           u"Live screen actions are not allowed right now (check Act mode and screen sharing)."_s});
                return;
            }
            const Result<QList<ActionStep>> parsed = parseActionBatch(arguments);
            if (!parsed) {
                done(parsed.error());
                return;
            }
            const bool needsInput = std::any_of(parsed.value().cbegin(), parsed.value().cend(), stepRequiresInput);
            IInputBackend *backend = shared->deps.input ? shared->deps.input() : nullptr;
            if (needsInput && !backend) {
#ifdef Q_OS_WIN
                done(Error{ErrorCode::NotSupported,
                           u"Nexa cannot perform desktop actions on this PC: Windows SendInput is unavailable."_s});
#else
                done(Error{ErrorCode::NotSupported,
                           u"Nexa cannot perform desktop actions on this desktop: the root helper is not installed "
                           "(%1), the desktop offers no remote-control portal, and there is no X11 fallback."_s
                               .arg(HelperClient::installCommand())});
#endif
                return;
            }

            // Cancel any superseded batch cleanly before starting a new one.
            if (shared->cancelActive) shared->cancelActive();

            auto run = std::make_shared<BatchRun>();
            run->shared = shared;
            run->generation = ++shared->generation;
            run->backend = backend;
            run->steps = parsed.value();
            run->imageSpace = arguments.value(u"space"_s).toString().trimmed().toLower() != u"screen"_s;
            run->returnFrame = boolArg(arguments, u"return_frame"_s).value_or(true);
            run->includeA11y = boolArg(arguments, u"include_a11y"_s).value_or(false);
            run->done = std::move(done);
            run->batchClock.start();

            // Capture user's real pointer position and pre-action frame upfront for parked-cursor restore
            // and zero-cost post-action visual diff verification.
            const std::optional<ScreenFrame> initialFrame =
                shared->deps.screenStream ? shared->deps.screenStream->latestFrame() : std::nullopt;
            if (initialFrame && !initialFrame->image.isNull()) {
                run->preActionImage = initialFrame->image;
            }
            const bool anyPointerStep =
                std::any_of(run->steps.cbegin(), run->steps.cend(), stepMovesPointer);
            if (anyPointerStep && shared->deps.parkUserCursor && shared->deps.parkUserCursor()) {
                QSize scr = initialFrame && initialFrame->realSize.isValid() ? initialFrame->realSize
                                                                             : primaryScreenPixelSize();
                if (shared->deps.takeoverGuard && shared->deps.takeoverGuard->lastPhysicalPosition().has_value()
                    && scr.isValid() && !scr.isEmpty()) {
                    const QPoint rawPt = *shared->deps.takeoverGuard->lastPhysicalPosition();
                    run->savedUserPointer = QPoint(qBound(0, rawPt.x(), scr.width() - 1),
                                                   qBound(0, rawPt.y(), scr.height() - 1));
                    run->savedPointerScreen = scr;
                } else if (!QGuiApplication::platformName().contains(u"wayland"_s, Qt::CaseInsensitive)
                           && scr.isValid() && !scr.isEmpty()) {
                    const QPoint logical = QCursor::pos();
                    const QScreen *s = QGuiApplication::primaryScreen();
                    const QRect geo = s ? s->geometry() : QRect();
                    if (geo.width() > 0 && geo.height() > 0) {
                        const double sx = double(scr.width()) / double(geo.width());
                        const double sy = double(scr.height()) / double(geo.height());
                        run->savedUserPointer =
                            QPoint(qBound(0, int(std::lround((logical.x() - geo.x()) * sx)), scr.width() - 1),
                                   qBound(0, int(std::lround((logical.y() - geo.y()) * sy)), scr.height() - 1));
                    } else {
                        const double dpr = s ? s->devicePixelRatio() : 1.0;
                        run->savedUserPointer = QPoint(qBound(0, int(std::lround(logical.x() * dpr)), scr.width() - 1),
                                                       qBound(0, int(std::lround(logical.y() * dpr)), scr.height() - 1));
                    }
                    run->savedPointerScreen = scr;
                }
            }

            // If a batch queues multiple separate click steps, project numbered preview AI cursors upfront!
            if (shared->deps.onMultiCursor) {
                QList<std::pair<QPoint, QString>> clickTargets;
                for (const ActionStep &st : run->steps) {
                    if ((st.op == u"click"_s || st.op == u"double_click"_s || st.op == u"right_click"_s)
                        && st.x >= 0 && st.y >= 0) {
                        if (const Result<MappedPoint> mp = mapPoint(st.x, st.y, run->imageSpace, initialFrame)) {
                            clickTargets.append({QPoint(mp.value().x, mp.value().y), st.label});
                        }
                    }
                }
                if (clickTargets.size() >= 2) {
                    for (qsizetype i = 0; i < clickTargets.size(); ++i) {
                        shared->deps.onMultiCursor(int(i + 1), clickTargets.at(i).first, clickTargets.at(i).second);
                    }
                }
            }

            std::weak_ptr<BatchRun> weakRun = run;
            shared->cancelActive = [weakRun] {
                if (auto active = weakRun.lock()) {
                    active->finish(Error{ErrorCode::Cancelled, u"Cancelled."_s});
                }
            };

            run->runStep(0);
        },
        [shared] {
            ++shared->generation;
            if (shared->cancelActive) {
                auto cancel = std::exchange(shared->cancelActive, nullptr);
                cancel();
            }
        }));
}

} // namespace nexa
