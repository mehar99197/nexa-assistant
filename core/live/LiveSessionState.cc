#include "core/live/LiveSessionState.h"

#include <algorithm>

using namespace Qt::StringLiterals;

namespace nexa {

bool LiveSessionState::isActive() const {
    return phase_ != LivePhase::Off && phase_ != LivePhase::Stopping;
}

bool LiveSessionState::screenWatchActive() const {
    return isActive() && phase_ != LivePhase::PausedByUser && !screenBlinded_;
}

bool LiveSessionState::micActive() const {
    return isActive() && phase_ != LivePhase::PausedByUser && inputMode_ == LiveInputMode::Voice && !micMuted_;
}

bool LiveSessionState::inputToolsAllowed() const {
    return isActive() && phase_ != LivePhase::PausedByUser && mode_ == LiveModeKind::Act;
}

void LiveSessionState::enter(LiveModeKind mode, LiveEngineKind engine) {
    mode_ = mode;
    engine_ = engine;
    phase_ = LivePhase::Watching;
    micMuted_ = false;
    screenBlinded_ = false;
    pauseReason_.clear();
    lastEscapeMs_.reset();
}

void LiveSessionState::exit() {
    phase_ = LivePhase::Off;
    micMuted_ = false;
    screenBlinded_ = false;
    pauseReason_.clear();
    lastEscapeMs_.reset();
}

void LiveSessionState::setPhase(LivePhase phase) {
    phase_ = phase;
    if (phase_ != LivePhase::PausedByUser) pauseReason_.clear();
    if (phase_ == LivePhase::Off) lastEscapeMs_.reset();
}

void LiveSessionState::setMode(LiveModeKind mode) {
    mode_ = mode;
}

void LiveSessionState::setEngine(LiveEngineKind engine) {
    engine_ = engine;
}

void LiveSessionState::setInputMode(LiveInputMode input) {
    inputMode_ = input;
}

void LiveSessionState::setMicMuted(bool muted) {
    micMuted_ = muted;
}

void LiveSessionState::setScreenBlinded(bool blinded) {
    screenBlinded_ = blinded;
}

void LiveSessionState::pauseByUser(const QString &reason) {
    if (!isActive()) return;
    pauseReason_ = reason.trimmed();
    phase_ = LivePhase::PausedByUser;
}

void LiveSessionState::resumeFromPause() {
    if (phase_ != LivePhase::PausedByUser) return;
    pauseReason_.clear();
    phase_ = LivePhase::Watching;
}

bool LiveSessionState::recordEscapePress(qint64 nowMs, qint64 windowMs) {
    const qint64 effectiveWindow = std::max<qint64>(0, windowMs);
    if (lastEscapeMs_.has_value() && nowMs >= *lastEscapeMs_ && (nowMs - *lastEscapeMs_) <= effectiveWindow) {
        lastEscapeMs_.reset();
        return true;
    }
    lastEscapeMs_ = nowMs;
    return false;
}

QString LiveSessionState::phaseLabel(LivePhase phase) {
    switch (phase) {
    case LivePhase::Off: return u"Off"_s;
    case LivePhase::Starting: return u"Starting"_s;
    case LivePhase::Watching: return u"Watching"_s;
    case LivePhase::Listening: return u"Listening"_s;
    case LivePhase::Thinking: return u"Thinking"_s;
    case LivePhase::Acting: return u"Acting"_s;
    case LivePhase::Guiding: return u"Guiding"_s;
    case LivePhase::AwaitingApproval: return u"Awaiting approval"_s;
    case LivePhase::PausedByUser: return u"Paused"_s;
    case LivePhase::Stopping: return u"Stopping"_s;
    }
    return u"Off"_s;
}

} // namespace nexa
