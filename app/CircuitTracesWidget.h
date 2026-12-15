#pragma once

#include <QColor>
#include <QHash>
#include <QPixmap>
#include <QPushButton>
#include <QRect>
#include <QRegion>
#include <QTimer>
#include <QWidget>

namespace nexa {

// Houses the central Character/Core chamber flanked by the 4 wired Core System circuit cards
// (MEMORY, SKILLS, CHARACTER, SETTINGS) and paints animated glowing PCB circuit traces between them.
class CircuitTracesWidget : public QWidget {
    Q_OBJECT
public:
    explicit CircuitTracesWidget(QWidget *parent = nullptr);

    void setCenterWidget(QWidget *center);
    void setActiveModule(const QString &moduleId);   // "", "memory", "skills", "character", "settings"
    void setNodeSubtitle(const QString &moduleId, const QString &subtitle);
    void setThemeColors(const QColor &primary, const QColor &secondary, const QColor &line);
    void setAnimated(bool animated);
    void setBusy(bool busy);
    void setCompactNodes(bool compact);
    void setSideNodesVisible(bool visible);

signals:
    void moduleClicked(const QString &moduleId);

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    QPushButton *makeNodeButton(const QString &id, const QString &title, const QString &subtitle);
    void refreshButtonStates();
    void updateTimer();
    void invalidateCache();
    void ensureStaticCache();
    QRegion pulseDotRegion(double pulse) const;

    QWidget *centerHost_{nullptr};
    QWidget *centerWidget_{nullptr};
    QHash<QString, QPushButton *> buttons_;
    QHash<QString, QString> titles_;
    QHash<QString, QString> subtitles_;
    QHash<QString, QColor> traceColors_;
    QString activeModule_;
    QColor primary_{QColor(0x22, 0xD3, 0xEE)};
    QColor secondary_{QColor(0x8B, 0x5C, 0xF6)};
    QColor line_{QColor(0x26, 0x33, 0x45)};
    QPixmap staticCache_;
    qreal cacheDpr_{0.0};
    QRect cachedCenterRect_;
    QRegion lastPulseRegion_;
    double pulse_{0.0};
    bool animated_{true};
    bool busy_{false};
    bool compactNodes_{false};
    bool sideNodesVisible_{true};
    QTimer timer_;
};

} // namespace nexa
