#pragma once

#include <QColor>
#include <QPixmap>
#include <QPointF>
#include <QTimer>
#include <QVector>
#include <QWidget>

namespace nexa {

// Rotating 3D orthographic dot-matrix Earth globe for the "Your World" Daily Briefing panel.
class WorldGlobeWidget : public QWidget {
    Q_OBJECT
public:
    explicit WorldGlobeWidget(QWidget *parent = nullptr);

    void setAccent(const QColor &primary, const QColor &secondary);
    void setPinLocation(double latDeg, double lonDeg);
    void setAnimated(bool animated);
    void setBusy(bool busy);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    struct GlobeDot {
        double latRad;
        double lonRad;
        bool land;
    };

    void buildDots();
    void updateTimer();
    void ensureSphereCache();

    QVector<GlobeDot> dots_;
    QColor primary_{QColor(0x22, 0xD3, 0xEE)};
    QColor secondary_{QColor(0x8B, 0x5C, 0xF6)};
    QPixmap sphereCache_;
    qreal cacheDpr_{0.0};
    double rotationRad_{0.95};
    double pinLatDeg_{30.2};
    double pinLonDeg_{71.5};
    double pulsePhase_{0.0};
    bool animated_{true};
    bool busy_{false};
    bool hovered_{false};
    QTimer timer_;
};

} // namespace nexa
