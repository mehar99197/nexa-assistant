#pragma once

#include <QImage>
#include <QRect>

namespace nexa {

// Result of comparing two consecutive screen frames.
struct FrameDiff {
    double changeScore{0.0};        // 0.0 (identical) .. 1.0 (completely changed)
    QRect dirtyRect;                // bounding rect of changed region in `curr` image coordinates
};

// Pure, sub-millisecond image change detector. Samples both images across a compact uniform grid
// (up to 160x90 cells; every pixel for smaller images) and reports the changed-cell fraction plus
// the tight bounding rectangle mapped back to `curr.rect()`. Returns changeScore = 1.0 and
// dirtyRect = curr.rect() when `prev` is null or has different dimensions from `curr`.
FrameDiff computeFrameDiff(const QImage &prev, const QImage &curr, int channelThreshold = 14);

} // namespace nexa
