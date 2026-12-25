#include "core/live/LiveMetrics.h"

#include <QStringList>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace nexa {

double LiveMetrics::Snapshot::encodeSkipPercent() const {
    if (framesCaptured == 0) return 0.0;
    return (100.0 * double(framesEncodeSkipped)) / double(framesCaptured);
}

double LiveMetrics::Snapshot::bandwidthSavedKb() const {
    return double(bytesSaved) / 1024.0;
}

QString LiveMetrics::Snapshot::compactBadge() const {
    switch (lastEvent) {
    case LastEventKind::FastPath:
        if (lastFastPathMs >= 0) return u"%1ms ⚡"_s.arg(lastFastPathMs);
        break;
    case LastEventKind::Action:
        if (lastActionMs >= 0) return u"%1ms"_s.arg(lastActionMs);
        break;
    case LastEventKind::Response:
        if (lastResponseMs >= 0) return u"%1ms"_s.arg(lastResponseMs);
        break;
    case LastEventKind::Frame:
        if (framesCaptured > 0) return u"%1ms"_s.arg(qMax<qint64>(1, qRound64(lastEncodeMs)));
        break;
    case LastEventKind::None:
        break;
    }
    if (lastFastPathMs >= 0) return u"%1ms ⚡"_s.arg(lastFastPathMs);
    if (lastActionMs >= 0) return u"%1ms"_s.arg(lastActionMs);
    if (lastResponseMs >= 0) return u"%1ms"_s.arg(lastResponseMs);
    if (framesCaptured > 0) return u"%1ms"_s.arg(qMax<qint64>(1, qRound64(lastEncodeMs)));
    return {};
}

QString LiveMetrics::Snapshot::detailedSummary() const {
    QStringList lines;
    lines.append(u"Nexa Live C++ Telemetry"_s);
    if (framesCaptured > 0) {
        lines.append(u"• Frame encode: %1 ms last / %2 ms avg (%3/%4 identical skipped — %5%)"_s
                         .arg(lastEncodeMs, 0, 'f', 1)
                         .arg(avgEncodeMs, 0, 'f', 1)
                         .arg(framesEncodeSkipped)
                         .arg(framesCaptured)
                         .arg(encodeSkipPercent(), 0, 'f', 0));
    }
    if (videoFramesSent > 0 || videoFramesSkipped > 0) {
        lines.append(u"• Stream efficiency: %1 sent, %2 skipped (%3 KB saved)"_s
                         .arg(videoFramesSent)
                         .arg(videoFramesSkipped)
                         .arg(bandwidthSavedKb(), 0, 'f', 0));
    }
    if (lastResponseMs >= 0) {
        lines.append(u"• Response latency (TTFA/TTFT): %1 ms"_s.arg(lastResponseMs));
    }
    if (lastActionMs >= 0) {
        QString actLine = u"• Action batch: %1 ms"_s.arg(lastActionMs);
        if (lastSettleMs >= 0) actLine += u" (settle %1 ms)"_s.arg(lastSettleMs);
        if (lastVisualChangeScore >= 0.0) {
            actLine += u", diff %1%"_s.arg(lastVisualChangeScore * 100.0, 0, 'f', 1);
        }
        lines.append(actLine);
    }
    if (fastPathHits > 0) {
        lines.append(u"• Zero-AI C++ fast path: %1 hit(s), last %2 ms"_s.arg(fastPathHits).arg(lastFastPathMs));
    }
    if (privacyRedactions > 0) {
        lines.append(u"• Privacy Shield: %1 frame(s) redacted in RAM"_s.arg(privacyRedactions));
    }
    return lines.join(u'\n');
}

void LiveMetrics::recordFrame(double encodeMs, bool jpegReused, qsizetype jpegBytes, double changeScore) {
    Q_UNUSED(changeScore);
    Q_UNUSED(jpegBytes);
    const double clamped = std::max(0.0, encodeMs);
    ++snap_.framesCaptured;
    if (jpegReused) ++snap_.framesEncodeSkipped;
    snap_.lastEncodeMs = clamped;
    totalEncodeMs_ += clamped;
    snap_.avgEncodeMs = totalEncodeMs_ / double(snap_.framesCaptured);
    if (snap_.lastEvent == LastEventKind::None) {
        snap_.lastEvent = LastEventKind::Frame;
    }
}

void LiveMetrics::recordVideoFrameSent() {
    ++snap_.videoFramesSent;
}

void LiveMetrics::recordVideoFrameSkipped(qsizetype jpegBytes) {
    ++snap_.videoFramesSkipped;
    if (jpegBytes > 0) {
        snap_.bytesSaved += quint64(jpegBytes);
    }
}

void LiveMetrics::recordResponseLatency(qint64 elapsedMs) {
    if (elapsedMs < 0) return;
    snap_.lastResponseMs = elapsedMs;
    snap_.lastEvent = LastEventKind::Response;
}

void LiveMetrics::recordActionLatency(qint64 actionMs, qint64 settleMs, double visualChangeScore) {
    if (actionMs >= 0) {
        snap_.lastActionMs = actionMs;
        snap_.lastEvent = LastEventKind::Action;
    }
    if (settleMs >= 0) snap_.lastSettleMs = settleMs;
    snap_.lastVisualChangeScore = visualChangeScore;
}

void LiveMetrics::recordFastPathHit(qint64 elapsedMs) {
    ++snap_.fastPathHits;
    snap_.lastFastPathMs = std::max<qint64>(0, elapsedMs);
    snap_.lastResponseMs = snap_.lastFastPathMs;
    snap_.lastEvent = LastEventKind::FastPath;
}

void LiveMetrics::recordPrivacyRedaction() {
    ++snap_.privacyRedactions;
}

void LiveMetrics::reset() {
    snap_ = Snapshot{};
    totalEncodeMs_ = 0.0;
}

} // namespace nexa
