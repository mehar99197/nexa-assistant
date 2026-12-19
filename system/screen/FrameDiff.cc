#include "system/screen/FrameDiff.h"

#include <QRgb>

#include <algorithm>
#include <cstdlib>

namespace nexa {

namespace {

constexpr int kMaxGridWidth = 160;
constexpr int kMaxGridHeight = 90;

bool isThreeByteRgb(QImage::Format format) {
    return format == QImage::Format_RGB888 || format == QImage::Format_BGR888;
}

bool isFourByteRgb(QImage::Format format) {
    switch (format) {
    case QImage::Format_RGB32:
    case QImage::Format_ARGB32:
    case QImage::Format_ARGB32_Premultiplied:
    case QImage::Format_RGBX8888:
    case QImage::Format_RGBA8888:
    case QImage::Format_RGBA8888_Premultiplied:
    case QImage::Format_BGR30:
    case QImage::Format_A2BGR30_Premultiplied:
    case QImage::Format_RGB30:
    case QImage::Format_A2RGB30_Premultiplied:
        return format == QImage::Format_RGB32 || format == QImage::Format_ARGB32
               || format == QImage::Format_ARGB32_Premultiplied || format == QImage::Format_RGBX8888
               || format == QImage::Format_RGBA8888 || format == QImage::Format_RGBA8888_Premultiplied;
    default:
        return false;
    }
}

bool channelDiffExceeds(int a, int b, int threshold) {
    return std::abs(a - b) > threshold;
}

bool pixelDiffersFast3(const uchar *lineA, const uchar *lineB, int x, int threshold) {
    const int offset = x * 3;
    return channelDiffExceeds(lineA[offset], lineB[offset], threshold)
           || channelDiffExceeds(lineA[offset + 1], lineB[offset + 1], threshold)
           || channelDiffExceeds(lineA[offset + 2], lineB[offset + 2], threshold);
}

bool pixelDiffersFast4(const uchar *lineA, const uchar *lineB, int x, QImage::Format format, int threshold) {
    const int offset = x * 4;
    if (format == QImage::Format_RGBX8888 || format == QImage::Format_RGBA8888
        || format == QImage::Format_RGBA8888_Premultiplied) {
        return channelDiffExceeds(lineA[offset], lineB[offset], threshold)
               || channelDiffExceeds(lineA[offset + 1], lineB[offset + 1], threshold)
               || channelDiffExceeds(lineA[offset + 2], lineB[offset + 2], threshold);
    }
    // Format_RGB32 / ARGB32 / ARGB32_Premultiplied: QRgb layout in host endianness.
    const QRgb a = reinterpret_cast<const QRgb *>(lineA)[x];
    const QRgb b = reinterpret_cast<const QRgb *>(lineB)[x];
    return channelDiffExceeds(qRed(a), qRed(b), threshold)
           || channelDiffExceeds(qGreen(a), qGreen(b), threshold)
           || channelDiffExceeds(qBlue(a), qBlue(b), threshold);
}

bool pixelDiffersGeneric(const QImage &prev, const QImage &curr, int x, int y, int threshold) {
    const QRgb a = prev.pixel(x, y);
    const QRgb b = curr.pixel(x, y);
    return channelDiffExceeds(qRed(a), qRed(b), threshold)
           || channelDiffExceeds(qGreen(a), qGreen(b), threshold)
           || channelDiffExceeds(qBlue(a), qBlue(b), threshold);
}

} // namespace

FrameDiff computeFrameDiff(const QImage &prev, const QImage &curr, int channelThreshold) {
    if (curr.isNull() || curr.width() <= 0 || curr.height() <= 0) {
        return FrameDiff{};
    }
    if (prev.isNull() || prev.size() != curr.size()) {
        return FrameDiff{1.0, curr.rect()};
    }

    const int threshold = std::clamp(channelThreshold, 0, 255);
    const int width = curr.width();
    const int height = curr.height();
    const int gridW = std::min(width, kMaxGridWidth);
    const int gridH = std::min(height, kMaxGridHeight);

    const bool sameFormat = prev.format() == curr.format();
    const bool useFast3 = sameFormat && isThreeByteRgb(curr.format());
    const bool useFast4 = sameFormat && !useFast3 && isFourByteRgb(curr.format());
    const QImage::Format fmt = curr.format();

    int changedCells = 0;
    int minX = width;
    int minY = height;
    int maxX = -1;
    int maxY = -1;

    for (int gy = 0; gy < gridH; ++gy) {
        const int y0 = int((qint64(gy) * height) / gridH);
        const int y1 = int((qint64(gy + 1) * height) / gridH);
        const int sampleY = std::min(height - 1, (y0 + y1) / 2);

        const uchar *linePrev = (useFast3 || useFast4) ? prev.constScanLine(sampleY) : nullptr;
        const uchar *lineCurr = (useFast3 || useFast4) ? curr.constScanLine(sampleY) : nullptr;

        for (int gx = 0; gx < gridW; ++gx) {
            const int x0 = int((qint64(gx) * width) / gridW);
            const int x1 = int((qint64(gx + 1) * width) / gridW);
            const int sampleX = std::min(width - 1, (x0 + x1) / 2);

            bool changed = false;
            if (useFast3) {
                changed = pixelDiffersFast3(linePrev, lineCurr, sampleX, threshold);
            } else if (useFast4) {
                changed = pixelDiffersFast4(linePrev, lineCurr, sampleX, fmt, threshold);
            } else {
                changed = pixelDiffersGeneric(prev, curr, sampleX, sampleY, threshold);
            }

            if (changed) {
                ++changedCells;
                if (x0 < minX) minX = x0;
                if (y0 < minY) minY = y0;
                const int cellMaxX = std::max(x0, x1 - 1);
                const int cellMaxY = std::max(y0, y1 - 1);
                if (cellMaxX > maxX) maxX = cellMaxX;
                if (cellMaxY > maxY) maxY = cellMaxY;
            }
        }
    }

    if (changedCells == 0) {
        return FrameDiff{0.0, QRect{}};
    }

    const double totalCells = double(gridW) * double(gridH);
    const double score = std::clamp(double(changedCells) / totalCells, 0.0, 1.0);
    const QRect dirty = QRect(QPoint(minX, minY), QPoint(maxX, maxY)).intersected(curr.rect());
    return FrameDiff{score, dirty};
}

} // namespace nexa
