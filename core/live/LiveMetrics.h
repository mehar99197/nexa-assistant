#pragma once

#include <QString>
#include <QtGlobal>

namespace nexa {

// Lightweight real-time telemetry accumulator (Value-Model / Metrics Collector) for Nexa Live.
// Tracks frame encode latency, zero-encode diff skip savings, WebSocket bandwidth avoided,
// prompt-to-first-response latency (TTFA/TTFT), action batch execution latency, C++ fast-path
// hits, and Privacy Shield redactions with zero locks or heap allocations on the hot path.
class LiveMetrics {
public:
    enum class LastEventKind { None, Frame, Response, Action, FastPath };

    struct Snapshot {
        quint64 framesCaptured{0};
        quint64 framesEncodeSkipped{0};
        double lastEncodeMs{0.0};
        double avgEncodeMs{0.0};
        quint64 videoFramesSent{0};
        quint64 videoFramesSkipped{0};
        quint64 bytesSaved{0};
        qint64 lastResponseMs{-1};
        qint64 lastActionMs{-1};
        qint64 lastSettleMs{-1};
        double lastVisualChangeScore{-1.0};
        quint64 fastPathHits{0};
        qint64 lastFastPathMs{-1};
        quint64 privacyRedactions{0};
        LastEventKind lastEvent{LastEventKind::None};

        double encodeSkipPercent() const;
        double bandwidthSavedKb() const;
        QString compactBadge() const;
        QString detailedSummary() const;
    };

    void recordFrame(double encodeMs, bool jpegReused, qsizetype jpegBytes, double changeScore);
    void recordVideoFrameSent();
    void recordVideoFrameSkipped(qsizetype jpegBytes);
    void recordResponseLatency(qint64 elapsedMs);
    void recordActionLatency(qint64 actionMs, qint64 settleMs, double visualChangeScore);
    void recordFastPathHit(qint64 elapsedMs);
    void recordPrivacyRedaction();

    Snapshot snapshot() const { return snap_; }
    void reset();

private:
    Snapshot snap_;
    double totalEncodeMs_{0.0};
};

} // namespace nexa
