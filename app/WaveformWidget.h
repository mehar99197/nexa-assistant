#pragma once

#include "ui/NexaCoreSpec.h"

#include <QColor>
#include <QTimer>
#include <QWidget>

namespace nexa {

// Compact reactive voice waveform visualizer for the Center Stage and Floating Mini-Overlay.
class WaveformWidget : public QWidget {
    Q_OBJECT
public:
    explicit WaveformWidget(QWidget *parent = nullptr);

    void setMode(CoreMode mode);
    void setLevel(double level);
    void setColors(const QColor &primary, const QColor &secondary);
    void setBarCount(int count);
    void setAnimated(bool animated);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    void updateTimer();

    CoreMode mode_{CoreMode::Idle};
    double level_{0.0};
    double smoothLevel_{0.0};
    double phase_{0.0};
    int bars_{24};
    bool animated_{true};
    QColor primary_{QColor(0x22, 0xD3, 0xEE)};
    QColor secondary_{QColor(0x8B, 0x5C, 0xF6)};
    QTimer timer_;
};

} // namespace nexa
