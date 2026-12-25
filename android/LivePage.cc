#include "LivePage.h"

#include "ui/NexaCoreWidget.h"
#include "ui/NexaIcons.h"

#include <QFrame>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPixmap>
#include <QPolygonF>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

using namespace Qt::StringLiterals;

namespace nexa {

namespace detail {

// Renders the live PC screen (or Android camera) frame aspect-fit inside a dark rounded viewport,
// with the desktop's OverlayScene JSON (watch border, Guide boxes/arrows/callouts/paths, click
// ripples, drag trails, and numbered AI cursors) painted directly on top in accurate coordinates.
class LivePreviewCanvas : public QWidget {
public:
    explicit LivePreviewCanvas(QWidget *parent = nullptr) : QWidget(parent) {
        setMinimumHeight(110);
        setMaximumHeight(240);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }

    void setTokens(const ThemeTokens &tokens) {
        tokens_ = tokens;
        update();
    }

    void setPlaceholder(const QString &text) {
        if (placeholder_ == text) return;
        placeholder_ = text;
        if (frame_.isNull()) update();
    }

    void setFrame(const QImage &frame) {
        frame_ = frame;
        pixmapDirty_ = true;
        update();
    }

    bool hasFrame() const { return !frame_.isNull(); }

    void setOverlayJson(const QString &json) {
        if (json == overlayJson_) return;
        overlayJson_ = json;
        if (json.trimmed().isEmpty()) {
            overlay_ = {};
        } else {
            const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8());
            overlay_ = doc.isObject() ? doc.object() : QJsonObject{};
        }
        update();
    }

    void clear() {
        const bool hadContent = !frame_.isNull() || !overlayJson_.isEmpty();
        frame_ = {};
        cachedPixmap_ = {};
        cachedTargetSize_ = {};
        pixmapDirty_ = false;
        overlayJson_.clear();
        overlay_ = {};
        if (hadContent) update();
    }

protected:
    void resizeEvent(QResizeEvent *event) override {
        QWidget::resizeEvent(event);
        pixmapDirty_ = true;
    }

    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        const QRectF outer = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
        QPainterPath clip;
        clip.addRoundedRect(outer, 12.0, 12.0);
        p.fillPath(clip, tokens_.ground.isValid() ? tokens_.ground : QColor(0x0b, 0x10, 0x1a));
        p.setClipPath(clip);

        QRectF drawRect = outer.adjusted(4.0, 4.0, -4.0, -4.0);
        if (!frame_.isNull() && frame_.width() > 0 && frame_.height() > 0) {
            const QSizeF imgSize(frame_.size());
            const QSizeF fit = imgSize.scaled(drawRect.size(), Qt::KeepAspectRatio);
            const double dx = drawRect.x() + (drawRect.width() - fit.width()) * 0.5;
            const double dy = drawRect.y() + (drawRect.height() - fit.height()) * 0.5;
            drawRect = QRectF(dx, dy, fit.width(), fit.height());
            const qreal dpr = std::max<qreal>(1.0, devicePixelRatioF());
            const QSize physSize(std::max(1, int(std::lround(fit.width() * dpr))),
                                 std::max(1, int(std::lround(fit.height() * dpr))));
            if (pixmapDirty_ || cachedPixmap_.isNull() || cachedTargetSize_ != physSize) {
                const QImage scaled =
                    (frame_.size() == physSize)
                        ? frame_
                        : frame_.scaled(physSize, Qt::IgnoreAspectRatio, Qt::FastTransformation);
                cachedPixmap_ = QPixmap::fromImage(scaled);
                cachedPixmap_.setDevicePixelRatio(dpr);
                cachedTargetSize_ = physSize;
                pixmapDirty_ = false;
            }
            p.drawPixmap(drawRect.topLeft(), cachedPixmap_);
        } else {
            p.setPen(tokens_.muted.isValid() ? tokens_.muted : QColor(0x98, 0xa4, 0xb3));
            p.drawText(outer.adjusted(16, 12, -16, -12), Qt::AlignCenter | Qt::TextWordWrap, placeholder_);
        }

        if (!overlay_.isEmpty()) {
            paintOverlay(p, drawRect);
        }

        p.setClipping(false);
        p.setPen(QPen(tokens_.line.isValid() ? tokens_.line : QColor(0x28, 0x33, 0x45), 1.2));
        p.setBrush(Qt::NoBrush);
        p.drawPath(clip);
    }

private:
    static QColor parseColor(const QString &hex, const QColor &fallback) {
        if (hex.isEmpty()) return fallback;
        const QColor c = QColor::fromString(hex);
        return c.isValid() ? c : fallback;
    }

    void paintOverlay(QPainter &p, const QRectF &targetRect) const {
        const double cw = overlay_.value(u"canvasW"_s).toDouble();
        const double ch = overlay_.value(u"canvasH"_s).toDouble();
        const double sx = cw > 1.0 ? (targetRect.width() / cw) : 1.0;
        const double sy = ch > 1.0 ? (targetRect.height() / ch) : 1.0;
        const double scaleAvg = std::max(0.25, std::min(sx, sy));

        const QColor accent = parseColor(overlay_.value(u"accent"_s).toString(),
                                         tokens_.act.isValid() ? tokens_.act : QColor(0x38, 0xbd, 0xf8));
        const QColor panel = parseColor(overlay_.value(u"panel"_s).toString(),
                                        tokens_.panel.isValid() ? tokens_.panel : QColor(0x0f, 0x17, 0x2a));
        const QColor textCol = parseColor(overlay_.value(u"text"_s).toString(),
                                          tokens_.text.isValid() ? tokens_.text : QColor(0xf8, 0xfa, 0xfc));

        const auto mapPt = [&](double x, double y) {
            return QPointF(targetRect.x() + x * sx, targetRect.y() + y * sy);
        };

        if (overlay_.value(u"watchBorder"_s).toBool()) {
            QColor rim = accent;
            rim.setAlphaF(0.65);
            p.setPen(QPen(rim, 2.5));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(targetRect.adjusted(1.5, 1.5, -1.5, -1.5), 8.0, 8.0);

            const QString badge = overlay_.value(u"watchBadge"_s).toString();
            if (!badge.isEmpty()) {
                QFont f = p.font();
                f.setPointSizeF(std::max(8.0, f.pointSizeF() * 0.78));
                f.setBold(true);
                p.setFont(f);
                const QFontMetricsF fm(f);
                const QRectF pill(targetRect.left() + 8.0, targetRect.top() + 8.0,
                                  fm.horizontalAdvance(badge) + 14.0, fm.height() + 6.0);
                QColor pillFill = panel;
                pillFill.setAlphaF(0.88);
                p.setPen(QPen(rim, 1.0));
                p.setBrush(pillFill);
                p.drawRoundedRect(pill, 6.0, 6.0);
                p.setPen(textCol);
                p.drawText(pill, Qt::AlignCenter, badge);
            }
        }

        const QJsonArray items = overlay_.value(u"items"_s).toArray();
        for (const QJsonValue &val : items) {
            const QJsonObject item = val.toObject();
            const QString kind = item.value(u"kind"_s).toString();
            const double opacity = std::clamp(item.value(u"opacity"_s).toDouble(1.0), 0.0, 1.0);
            if (opacity <= 0.01) continue;
            QColor col = parseColor(item.value(u"color"_s).toString(), accent);
            col.setAlphaF(opacity);
            const QString label = item.value(u"label"_s).toString();

            p.save();
            if (kind == u"box"_s || kind == u"callout"_s) {
                const QPointF tl = mapPt(item.value(u"x"_s).toDouble(), item.value(u"y"_s).toDouble());
                const double w = std::max(8.0, item.value(u"w"_s).toDouble() * sx);
                const double h = std::max(8.0, item.value(u"h"_s).toDouble() * sy);
                const QRectF r(tl.x(), tl.y(), w, h);
                QColor fill = col;
                fill.setAlphaF(opacity * 0.16);
                p.setPen(QPen(col, 2.0));
                p.setBrush(fill);
                p.drawRoundedRect(r, 5.0, 5.0);
                if (!label.isEmpty()) {
                    QFont f = p.font();
                    f.setPointSizeF(8.5);
                    f.setBold(true);
                    p.setFont(f);
                    const QFontMetricsF fm(f);
                    const QRectF tag(r.left(), std::max(targetRect.top() + 2.0, r.top() - fm.height() - 6.0),
                                     fm.horizontalAdvance(label) + 10.0, fm.height() + 4.0);
                    QColor tagBg = panel;
                    tagBg.setAlphaF(opacity * 0.92);
                    p.setBrush(tagBg);
                    p.setPen(QPen(col, 1.0));
                    p.drawRoundedRect(tag, 4.0, 4.0);
                    p.setPen(textCol);
                    p.drawText(tag, Qt::AlignCenter, label);
                }
            } else if (kind == u"circle"_s) {
                const QPointF tl = mapPt(item.value(u"x"_s).toDouble(), item.value(u"y"_s).toDouble());
                const double w = std::max(10.0, item.value(u"w"_s).toDouble() * sx);
                const double h = std::max(10.0, item.value(u"h"_s).toDouble() * sy);
                QColor fill = col;
                fill.setAlphaF(opacity * 0.14);
                p.setPen(QPen(col, 2.0));
                p.setBrush(fill);
                p.drawEllipse(QRectF(tl.x(), tl.y(), w, h));
            } else if (kind == u"arrow"_s || kind == u"drag"_s) {
                const QPointF from = mapPt(item.value(u"x"_s).toDouble(), item.value(u"y"_s).toDouble());
                const QPointF to = mapPt(item.value(u"toX"_s).toDouble(), item.value(u"toY"_s).toDouble());
                QPen pen(col, kind == u"arrow"_s ? 2.2 : 2.0);
                if (kind == u"drag"_s) pen.setStyle(Qt::DashLine);
                p.setPen(pen);
                p.drawLine(from, to);
                const double angle = std::atan2(to.y() - from.y(), to.x() - from.x());
                constexpr double kHead = 8.0;
                QPolygonF head;
                head << to
                     << QPointF(to.x() - kHead * std::cos(angle - 0.45), to.y() - kHead * std::sin(angle - 0.45))
                     << QPointF(to.x() - kHead * std::cos(angle + 0.45), to.y() - kHead * std::sin(angle + 0.45));
                p.setBrush(col);
                p.setPen(Qt::NoPen);
                p.drawPolygon(head);
            } else if (kind == u"ripple"_s) {
                const QPointF c = mapPt(item.value(u"x"_s).toDouble(), item.value(u"y"_s).toDouble());
                const double prog = std::clamp(item.value(u"progress"_s).toDouble(0.5), 0.0, 1.0);
                const double rad = (6.0 + prog * 22.0) * std::max(0.6, scaleAvg);
                p.setPen(QPen(col, 2.0));
                p.setBrush(Qt::NoBrush);
                p.drawEllipse(c, rad, rad);
            } else if (kind == u"cursor"_s) {
                const QPointF tip = mapPt(item.value(u"x"_s).toDouble(), item.value(u"y"_s).toDouble());
                QPolygonF pointer;
                pointer << tip << (tip + QPointF(0, 13)) << (tip + QPointF(3.5, 9.5)) << (tip + QPointF(9, 9.5));
                p.setPen(QPen(textCol, 1.2));
                p.setBrush(col);
                p.drawPolygon(pointer);
                if (!label.isEmpty()) {
                    QFont f = p.font();
                    f.setPointSizeF(8.0);
                    f.setBold(true);
                    p.setFont(f);
                    const QFontMetricsF fm(f);
                    const QRectF pill(tip.x() + 10.0, tip.y() + 8.0, fm.horizontalAdvance(label) + 10.0, fm.height() + 4.0);
                    QColor bg = panel;
                    bg.setAlphaF(opacity * 0.9);
                    p.setBrush(bg);
                    p.setPen(QPen(col, 1.0));
                    p.drawRoundedRect(pill, 4.0, 4.0);
                    p.setPen(textCol);
                    p.drawText(pill, Qt::AlignCenter, label);
                }
            } else if (kind == u"path"_s) {
                const QJsonArray pts = item.value(u"points"_s).toArray();
                if (pts.size() >= 2) {
                    QPainterPath path;
                    for (qsizetype i = 0; i < pts.size(); ++i) {
                        const QJsonArray pair = pts.at(i).toArray();
                        if (pair.size() < 2) continue;
                        const QPointF pt = mapPt(pair.at(0).toDouble(), pair.at(1).toDouble());
                        if (i == 0) path.moveTo(pt);
                        else path.lineTo(pt);
                    }
                    p.setPen(QPen(col, 2.0));
                    p.setBrush(Qt::NoBrush);
                    p.drawPath(path);
                }
            }
            p.restore();
        }
    }

    ThemeTokens tokens_{NexaTheme::tokens(ThemeScheme::Dark)};
    QImage frame_;
    QPixmap cachedPixmap_;
    QSize cachedTargetSize_;
    bool pixmapDirty_{false};
    QString overlayJson_;
    QJsonObject overlay_;
    QString placeholder_;
};

} // namespace detail

LivePage::LivePage(QWidget *parent)
    : QWidget(parent), tokens_(NexaTheme::tokens(ThemeScheme::Dark)) {
    setObjectName(u"livePage"_s);
    buildUi();
    applyStyles();
    syncControls();
}

LivePage::~LivePage() = default;

void LivePage::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // ---- Top Live HUD Header ----
    auto *header = new QHBoxLayout;
    header->setContentsMargins(12, 10, 12, 8);
    header->setSpacing(8);

    backButton_ = new QToolButton(this);
    backButton_->setObjectName(u"liveBackButton"_s);
    backButton_->setText(tr("←"));
    backButton_->setToolTip(tr("Back to chat"));
    backButton_->setMinimumSize(40, 40);
    connect(backButton_, &QToolButton::clicked, this, &LivePage::backToChatRequested);
    header->addWidget(backButton_);

    phaseCore_ = new NexaCoreWidget(this);
    phaseCore_->setObjectName(u"livePhaseCore"_s);
    phaseCore_->setShowNodes(false);
    phaseCore_->setDiameter(28);
    phaseCore_->setAnimated(false); // static header badge; keeps Android software rasterizer free for touch & video
    header->addWidget(phaseCore_);

    phaseLabel_ = new QLabel(tr("Nexa Live"), this);
    phaseLabel_->setObjectName(u"livePhaseLabel"_s);
    phaseLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    QFont phaseFont = NexaTheme::scaled(phaseLabel_->font(), 1.15);
    phaseFont.setBold(true);
    phaseLabel_->setFont(phaseFont);
    header->addWidget(phaseLabel_, 1);

    targetButton_ = new QPushButton(tr("PC Live"), this);
    targetButton_->setObjectName(u"liveTargetSwitch"_s);
    targetButton_->setToolTip(tr("Switch between PC Nexa Live and direct Phone Live"));
    connect(targetButton_, &QPushButton::clicked, this, [this] {
        emit targetSwitchRequested(target_ == Target::PcLive ? Target::PhoneLive : Target::PcLive);
    });
    header->addWidget(targetButton_);

    setupButton_ = new QToolButton(this);
    setupButton_->setObjectName(u"liveSetupButton"_s);
    setupButton_->setText(tr("⚙"));
    setupButton_->setToolTip(tr("Direct Phone Live & Nexa Account settings"));
    setupButton_->setMinimumSize(40, 40);
    connect(setupButton_, &QToolButton::clicked, this, &LivePage::setupRequested);
    header->addWidget(setupButton_);

    exitButton_ = new QPushButton(tr("Exit"), this);
    exitButton_->setObjectName(u"liveExitButton"_s);
    connect(exitButton_, &QPushButton::clicked, this, &LivePage::exitRequested);
    header->addWidget(exitButton_);

    root->addLayout(header);

    // ---- Stage body (direct layout — no QScroller TouchGesture intercepting single button taps on Android) ----
    auto *body = new QWidget(this);
    root->addWidget(body, 1);

    auto *col = new QVBoxLayout(body);
    col->setContentsMargins(14, 4, 14, 8);
    col->setSpacing(10);

    // ---- Live Screen / Camera Preview Stage ----
    previewFrame_ = new QFrame(body);
    previewFrame_->setObjectName(u"livePreviewFrame"_s);
    auto *previewLay = new QVBoxLayout(previewFrame_);
    previewLay->setContentsMargins(0, 0, 0, 0);
    previewCanvas_ = new detail::LivePreviewCanvas(previewFrame_);
    previewCanvas_->setObjectName(u"livePreviewCanvas"_s);
    previewLay->addWidget(previewCanvas_);
    col->addWidget(previewFrame_, 1);

    // ---- Mode / Engine / Camera / Mute Pill Row ----
    auto *pills = new QHBoxLayout;
    pills->setSpacing(5);

    modePill_ = new QFrame(body);
    modePill_->setObjectName(u"liveModePill"_s);
    auto *modeLay = new QHBoxLayout(modePill_);
    modeLay->setContentsMargins(2, 2, 2, 2);
    modeLay->setSpacing(2);

    actButton_ = new QPushButton(tr("Act"), modePill_);
    actButton_->setObjectName(u"liveModeAct"_s);
    actButton_->setCheckable(true);
    guideButton_ = new QPushButton(tr("Guide"), modePill_);
    guideButton_->setObjectName(u"liveModeGuide"_s);
    guideButton_->setCheckable(true);
    modeLay->addWidget(actButton_);
    modeLay->addWidget(guideButton_);
    pills->addWidget(modePill_);

    connect(actButton_, &QPushButton::clicked, this, [this] {
        actButton_->setChecked(true);
        guideButton_->setChecked(false);
        mode_ = u"act"_s;
        emit modeChanged(u"act"_s);
    });
    connect(guideButton_, &QPushButton::clicked, this, [this] {
        guideButton_->setChecked(true);
        actButton_->setChecked(false);
        mode_ = u"guide"_s;
        emit modeChanged(u"guide"_s);
    });

    engineButton_ = new QPushButton(tr("Universal"), body);
    engineButton_->setObjectName(u"liveEngineButton"_s);
    engineButton_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    engineButton_->setMinimumWidth(56);
    connect(engineButton_, &QPushButton::clicked, this, &LivePage::engineToggleRequested);
    pills->addWidget(engineButton_, 1);

    cameraButton_ = new QPushButton(tr("Camera Off"), body);
    cameraButton_->setObjectName(u"liveCameraButton"_s);
    cameraButton_->setCheckable(true);
    connect(cameraButton_, &QPushButton::clicked, this, &LivePage::cameraToggleRequested);
    pills->addWidget(cameraButton_);

    previewToggle_ = new QToolButton(body);
    previewToggle_->setObjectName(u"livePreviewToggle"_s);
    previewToggle_->setText(tr("Screen"));
    previewToggle_->setCheckable(true);
    previewToggle_->setChecked(true);
    connect(previewToggle_, &QToolButton::toggled, this, [this](bool on) {
        previewEnabled_ = on;
        if (previewFrame_) previewFrame_->setVisible(on);
        emit previewToggled(on);
    });
    pills->addWidget(previewToggle_);

    muteButton_ = new QToolButton(body);
    muteButton_->setObjectName(u"liveMuteButton"_s);
    muteButton_->setCheckable(true);
    muteButton_->setText(tr("Mic"));
    connect(muteButton_, &QToolButton::toggled, this, [this](bool muted) {
        micMuted_ = muted;
        muteButton_->setText(muted ? tr("Muted") : tr("Mic"));
        emit micMuteToggled(muted);
    });
    pills->addWidget(muteButton_);

    col->addLayout(pills);

    // ---- Contextual Strip 1: Transcript / Action Ticker (pinned above dock, always visible) ----
    auto *pinnedCol = new QVBoxLayout;
    pinnedCol->setContentsMargins(14, 4, 14, 4);
    pinnedCol->setSpacing(6);

    tickerStrip_ = new QFrame(this);
    tickerStrip_->setObjectName(u"liveTickerStrip"_s);
    auto *tickerLay = new QHBoxLayout(tickerStrip_);
    tickerLay->setContentsMargins(10, 6, 10, 6);
    tickerLabel_ = new QLabel(tickerStrip_);
    tickerLabel_->setObjectName(u"liveTickerLabel"_s);
    tickerLabel_->setWordWrap(true);
    tickerLabel_->setTextFormat(Qt::PlainText);
    tickerLay->addWidget(tickerLabel_, 1);
    tickerStrip_->hide();
    pinnedCol->addWidget(tickerStrip_);

    // ---- Contextual Strip 2: Guide Mode "Do it for me" ----
    doItButton_ = new QPushButton(tr("Do it for me"), this);
    doItButton_->setObjectName(u"liveDoItButton"_s);
    doItButton_->hide();
    connect(doItButton_, &QPushButton::clicked, this, &LivePage::doItForMeRequested);
    pinnedCol->addWidget(doItButton_);

    // ---- Contextual Strip 3: Inline Smart Live Safeguards Approval ----
    approvalStrip_ = new QFrame(this);
    approvalStrip_->setObjectName(u"liveApprovalStrip"_s);
    auto *appCol = new QVBoxLayout(approvalStrip_);
    appCol->setContentsMargins(12, 8, 12, 8);
    appCol->setSpacing(6);
    approvalTitle_ = new QLabel(approvalStrip_);
    approvalTitle_->setObjectName(u"liveApprovalTitle"_s);
    approvalTitle_->setTextFormat(Qt::PlainText);
    approvalDetail_ = new QLabel(approvalStrip_);
    approvalDetail_->setObjectName(u"liveApprovalDetail"_s);
    approvalDetail_->setWordWrap(true);
    approvalDetail_->setTextFormat(Qt::PlainText);
    appCol->addWidget(approvalTitle_);
    appCol->addWidget(approvalDetail_);
    auto *appBtns = new QHBoxLayout;
    appBtns->setSpacing(8);
    approveButton_ = new QPushButton(tr("Approve"), approvalStrip_);
    approveButton_->setObjectName(u"liveApproveButton"_s);
    denyButton_ = new QPushButton(tr("Deny"), approvalStrip_);
    denyButton_->setObjectName(u"liveDenyButton"_s);
    appBtns->addWidget(approveButton_, 1);
    appBtns->addWidget(denyButton_, 1);
    appCol->addLayout(appBtns);
    approvalStrip_->hide();
    pinnedCol->addWidget(approvalStrip_);

    connect(approveButton_, &QPushButton::clicked, this, [this] {
        if (!approvalId_) return;
        const quint64 id = *approvalId_;
        approvalId_.reset();
        approvalStrip_->hide();
        emit approvalDecided(id, true);
    });
    connect(denyButton_, &QPushButton::clicked, this, [this] {
        if (!approvalId_) return;
        const quint64 id = *approvalId_;
        approvalId_.reset();
        approvalStrip_->hide();
        emit approvalDecided(id, false);
    });

    // ---- Contextual Strip 4: Paused Takeover Strip ----
    pausedStrip_ = new QFrame(this);
    pausedStrip_->setObjectName(u"livePausedStrip"_s);
    auto *pauseCol = new QVBoxLayout(pausedStrip_);
    pauseCol->setContentsMargins(12, 8, 12, 8);
    pauseCol->setSpacing(6);
    pausedLabel_ = new QLabel(pausedStrip_);
    pausedLabel_->setObjectName(u"livePausedLabel"_s);
    pausedLabel_->setWordWrap(true);
    pausedLabel_->setTextFormat(Qt::PlainText);
    pauseCol->addWidget(pausedLabel_);
    auto *pauseBtns = new QHBoxLayout;
    pauseBtns->setSpacing(8);
    resumeButton_ = new QPushButton(tr("Resume"), pausedStrip_);
    resumeButton_->setObjectName(u"liveResumeButton"_s);
    pausedStopButton_ = new QPushButton(tr("Stop"), pausedStrip_);
    pausedStopButton_->setObjectName(u"livePausedStopButton"_s);
    pauseBtns->addWidget(resumeButton_, 1);
    pauseBtns->addWidget(pausedStopButton_, 1);
    pauseCol->addLayout(pauseBtns);
    pausedStrip_->hide();
    pinnedCol->addWidget(pausedStrip_);

    connect(resumeButton_, &QPushButton::clicked, this, &LivePage::resumeRequested);
    connect(pausedStopButton_, &QPushButton::clicked, this, &LivePage::stopRequested);

    root->addLayout(pinnedCol);

    // ---- Bottom Interactive Dock: Steer Text + Live Core Talk + Stop ----
    auto *steerRow = new QHBoxLayout;
    steerRow->setContentsMargins(14, 6, 14, 4);
    steerRow->setSpacing(8);

    steerInput_ = new QLineEdit(this);
    steerInput_->setObjectName(u"liveSteerInput"_s);
    steerInput_->setPlaceholderText(tr("Ask or steer live…"));
    steerInput_->setClearButtonEnabled(true);
    steerRow->addWidget(steerInput_, 1);

    steerSend_ = new QToolButton(this);
    steerSend_->setObjectName(u"liveSteerSend"_s);
    steerSend_->setIconSize(QSize(22, 22));
    steerSend_->setMinimumSize(44, 44);
    steerSend_->setToolTip(tr("Send live steering"));
    steerRow->addWidget(steerSend_);
    root->addLayout(steerRow);

    connect(steerInput_, &QLineEdit::returnPressed, this, &LivePage::submitSteer);
    connect(steerSend_, &QToolButton::clicked, this, &LivePage::submitSteer);

    auto *dockRow = new QHBoxLayout;
    dockRow->setContentsMargins(14, 4, 14, 14);
    dockRow->setSpacing(12);

    auto *talkCol = new QVBoxLayout;
    talkCol->setSpacing(4);
    talkButton_ = new NexaCoreButton(this);
    talkButton_->setObjectName(u"liveTalkButton"_s);
    talkButton_->setDiameter(68);
    talkButton_->setFixedSize(76, 76);
    talkButton_->setAccessibleName(tr("Live Talk"));
    talkHint_ = new QLabel(tr("Tap to speak or steer live"), this);
    talkHint_->setObjectName(u"liveTalkHint"_s);
    talkHint_->setAlignment(Qt::AlignHCenter);
    talkCol->addWidget(talkButton_, 0, Qt::AlignHCenter);
    talkCol->addWidget(talkHint_, 0, Qt::AlignHCenter);

    stopButton_ = new QPushButton(tr("Stop"), this);
    stopButton_->setObjectName(u"liveStopButton"_s);
    stopButton_->setMinimumHeight(48);
    connect(stopButton_, &QPushButton::clicked, this, &LivePage::stopRequested);

    dockRow->addStretch(1);
    dockRow->addLayout(talkCol);
    dockRow->addStretch(1);
    dockRow->addWidget(stopButton_, 0, Qt::AlignVCenter);
    root->addLayout(dockRow);

    connect(talkButton_, &NexaCoreButton::pressed, this, &LivePage::talkPressed);
    connect(talkButton_, &NexaCoreButton::released, this, &LivePage::talkReleased);
}

void LivePage::setTarget(Target target) {
    if (target_ == target) {
        syncControls();
        return;
    }
    target_ = target;
    clearPreview();
    syncControls();
}

void LivePage::setScheme(ThemeScheme scheme) {
    applyThemeTokens(NexaTheme::tokens(scheme));
}

void LivePage::applyThemeTokens(const ThemeTokens &tokens) {
    tokens_ = tokens;
    if (previewCanvas_) previewCanvas_->setTokens(tokens_);
    for (NexaCoreWidget *c : {phaseCore_, static_cast<NexaCoreWidget *>(talkButton_)}) {
        if (!c) continue;
        c->setGroundColor(tokens_.ground);
        c->setPanelColor(tokens_.panel);
        c->setLineColor(tokens_.line);
        c->setTextColor(tokens_.text);
        c->setMutedColor(tokens_.muted);
        c->setIdleColor(tokens_.idle);
        c->setWakeColor(tokens_.wake);
        c->setListenColor(tokens_.listen);
        c->setSttColor(tokens_.stt);
        c->setThinkColor(tokens_.think);
        c->setActColor(tokens_.act);
        c->setSpeakColor(tokens_.speak);
        c->setFastColor(tokens_.fast);
        c->setErrorColor(tokens_.error);
    }
    applyStyles();
    syncControls();
}

void LivePage::setPairedAvailable(bool paired) {
    pairedAvailable_ = paired;
    syncControls();
}

void LivePage::applyPcLiveState(const remote::LiveState &state) {
    if (target_ != Target::PcLive) return;
    liveActive_ = state.active;
    phaseKey_ = state.phase.isEmpty() ? (state.active ? u"watching"_s : u"off"_s) : state.phase;
    mode_ = state.mode == u"guide"_s ? u"guide"_s : u"act"_s;
    const QString normalizedEngine = state.engine.trimmed().toLower();
    if (normalizedEngine == u"gemini-live"_s) {
        engine_ = u"gemini-live"_s;
    } else if (normalizedEngine == u"openai-realtime"_s) {
        engine_ = u"openai-realtime"_s;
    } else {
        engine_ = u"universal"_s;
    }
    engineLabel_ = state.engineLabel;
    inputMode_ = state.inputMode == u"text"_s ? u"text"_s : u"voice"_s;
    micMuted_ = state.micMuted;
    screenBlinded_ = state.screenBlinded;
    tickerText_ = state.ticker.trimmed();
    paused_ = state.paused || phaseKey_ == u"paused"_s;
    pauseReason_ = state.pauseReason.trimmed();
    guidedAvailable_ = state.guidedAvailable && mode_ == u"guide"_s;
    guidedLabel_ = state.guidedLabel.trimmed();
    if (state.approvalId > 0) {
        approvalId_ = state.approvalId;
        approvalTool_ = state.approvalTool;
        approvalSummary_ = state.approvalSummary;
        approvalRisk_ = state.approvalRisk;
    } else {
        approvalId_.reset();
        approvalTool_.clear();
        approvalSummary_.clear();
        approvalRisk_.clear();
    }
    if (!liveActive_ || screenBlinded_) clearPreview();
    syncControls();
}

void LivePage::setPhoneLiveState(bool active, const QString &phaseKey, const QString &ticker,
                                 bool paused, const QString &pauseReason, bool micMuted,
                                 bool cameraOn, const QString &voiceLabel,
                                 const QString &engineKey, const QString &engineLabel) {
    if (target_ != Target::PhoneLive) return;
    liveActive_ = active;
    phaseKey_ = phaseKey.isEmpty() ? (active ? u"watching"_s : u"off"_s) : phaseKey;
    mode_ = u"act"_s;
    const QString norm = engineKey.trimmed().toLower();
    engine_ = (norm == u"nexa-ai"_s) ? u"nexa-ai"_s : u"gemini-live"_s;
    if (!engineLabel.trimmed().isEmpty()) {
        engineLabel_ = engineLabel.trimmed();
    } else if (engine_ == u"nexa-ai"_s) {
        engineLabel_ = tr("Nexa AI");
    } else {
        engineLabel_ = voiceLabel.isEmpty() ? tr("Gemini Live") : voiceLabel;
    }
    micMuted_ = micMuted;
    screenBlinded_ = false;
    cameraOn_ = cameraOn;
    tickerText_ = ticker.trimmed();
    paused_ = paused;
    pauseReason_ = pauseReason.trimmed();
    guidedAvailable_ = false;
    approvalId_.reset();
    if (!cameraOn_ && previewCanvas_) previewCanvas_->clear();
    syncControls();
}

void LivePage::setPreviewFrame(const QImage &frame) {
    if (target_ == Target::PcLive && screenBlinded_) return;
    if (previewCanvas_) previewCanvas_->setFrame(frame);
}

bool LivePage::hasPreviewFrame() const {
    return previewCanvas_ && previewCanvas_->hasFrame();
}

void LivePage::setOverlaySceneJson(const QString &json) {
    if (previewCanvas_) previewCanvas_->setOverlayJson(json);
}

void LivePage::clearPreview() {
    if (previewCanvas_) previewCanvas_->clear();
}

void LivePage::setVoiceAvailable(bool available) {
    voiceAvailable_ = available;
    syncControls();
}

void LivePage::setRecording(bool recording) {
    recording_ = recording;
    syncControls();
}

void LivePage::setAudioLevel(double level) {
    const double clamped = std::clamp(level, 0.0, 1.0);
    if (phaseCore_) phaseCore_->setLevel(clamped);
    if (talkButton_) talkButton_->setLevel(clamped);
}

void LivePage::setStatusNote(const QString &text) {
    tickerText_ = text.trimmed();
    syncControls();
}

bool LivePage::isApprovalVisible() const {
    return approvalStrip_ && !approvalStrip_->isHidden();
}

bool LivePage::isPausedVisible() const {
    return pausedStrip_ && !pausedStrip_->isHidden();
}

bool LivePage::isDoItVisible() const {
    return doItButton_ && !doItButton_->isHidden();
}

void LivePage::applyStyles() {
    const ThemeTokens &t = tokens_;
    setStyleSheet(
        u"QWidget#livePage { background-color: %1; color: %2; }"
        "QFrame#liveModePill { background-color: %3; border: 1px solid %4; border-radius: 10px; }"
        "QPushButton#liveModeAct, QPushButton#liveModeGuide { background: transparent; color: %5; border: none; "
        "border-radius: 7px; padding: 5px 8px; min-height: 32px; font-size: 12px; font-weight: 600; }"
        "QPushButton#liveModeAct:checked { background-color: %6; color: %7; }"
        "QPushButton#liveModeGuide:checked { background-color: %8; color: %7; }"
        "QPushButton#liveEngineButton, QPushButton#liveCameraButton, QPushButton#liveTargetSwitch, "
        "QToolButton#livePreviewToggle, QToolButton#liveMuteButton, QToolButton#liveBackButton, "
        "QToolButton#liveSetupButton { background-color: %3; color: %2; border: 1px solid %4; "
        "border-radius: 9px; padding: 5px 7px; min-height: 36px; font-size: 12px; }"
        "QPushButton#liveCameraButton:checked, QToolButton#livePreviewToggle:checked { border-color: %6; color: %6; }"
        "QPushButton#liveExitButton { background-color: %3; color: %2; border: 1px solid %4; border-radius: 9px; "
        "padding: 5px 9px; min-height: 36px; font-size: 12px; font-weight: 600; }"
        "QPushButton#liveStopButton, QPushButton#livePausedStopButton, QPushButton#liveDenyButton { "
        "background-color: %9; color: %7; border: none; border-radius: 10px; padding: 8px 16px; font-weight: 700; }"
        "QPushButton#liveApproveButton, QPushButton#liveResumeButton, QPushButton#liveDoItButton { "
        "background-color: %6; color: %7; border: none; border-radius: 10px; padding: 8px 16px; font-weight: 700; }"
        "QFrame#liveTickerStrip, QFrame#liveApprovalStrip, QFrame#livePausedStrip { "
        "background-color: %3; border: 1px solid %4; border-radius: 10px; }"
        "QFrame#liveApprovalStrip { border-color: %6; }"
        "QFrame#livePausedStrip { border-color: %9; }"
        "QLineEdit#liveSteerInput { background-color: %3; color: %2; border: 1px solid %4; border-radius: 10px; "
        "padding: 8px 12px; min-height: 40px; }"
        "QToolButton#liveSteerSend { background-color: %10; color: %7; border: none; border-radius: 10px; }"
        "QLabel#liveTalkHint { color: %5; }"_s
            .arg(t.ground.name(), t.text.name(), t.panel.name(), t.line.name(), t.muted.name(), t.act.name(),
                 t.onAccent.name(), t.speak.name(), t.error.name(), t.idle.name()));

    if (steerSend_) steerSend_->setIcon(NexaIcons::icon(NexaIcons::Kind::Send, t.onAccent, 22));
}

void LivePage::syncControls() {
    const bool pcMode = (target_ == Target::PcLive);
    const CoreMode cm = recording_ ? CoreMode::Listening : coreModeForPhase(phaseKey_);
    if (phaseCore_) phaseCore_->setMode(cm);
    if (talkButton_) {
        talkButton_->setMode(cm);
        talkButton_->setAnimated(liveActive_ || recording_);
    }

    if (phaseLabel_) {
        const QString display = phaseDisplayText(phaseKey_);
        if (phaseLabel_->text() != display) phaseLabel_->setText(display);
        const QColor accent = phaseAccent();
        if (accent != lastPhaseColor_) {
            lastPhaseColor_ = accent;
            phaseLabel_->setStyleSheet(u"color: %1;"_s.arg(accent.name()));
        }
    }

    if (targetButton_) {
        targetButton_->setText(pcMode ? tr("PC") : tr("Phone"));
        targetButton_->setVisible(pairedAvailable_ || !pcMode);
    }
    if (setupButton_) setupButton_->setVisible(!pcMode);

    if (modePill_) modePill_->setVisible(pcMode);
    if (actButton_ && guideButton_) {
        const QSignalBlocker b1(actButton_);
        const QSignalBlocker b2(guideButton_);
        actButton_->setChecked(mode_ != u"guide"_s);
        guideButton_->setChecked(mode_ == u"guide"_s);
    }

    if (engineButton_) {
        engineButton_->setVisible(true);
        if (!pcMode) {
            if (engine_ == u"nexa-ai"_s) {
                engineButton_->setText(tr("Nexa AI"));
                engineButton_->setToolTip(tr("Nexa AI (Pro) — tap to switch direct Live engine"));
            } else {
                engineButton_->setText(tr("Gemini"));
                engineButton_->setToolTip(tr("Gemini Live — tap to switch direct Live engine"));
            }
        } else if (engine_ == u"gemini-live"_s) {
            engineButton_->setText(tr("Gemini"));
            engineButton_->setToolTip(engineLabel_.isEmpty() ? tr("Gemini Live") : engineLabel_);
        } else if (engine_ == u"openai-realtime"_s) {
            engineButton_->setText(tr("OpenAI"));
            engineButton_->setToolTip(engineLabel_.isEmpty() ? tr("OpenAI Realtime") : engineLabel_);
        } else {
            const QString label = engineLabel_.isEmpty() ? tr("Universal") : engineLabel_;
            engineButton_->setText(label);
            engineButton_->setToolTip(label);
        }
    }

    if (cameraButton_) {
        cameraButton_->setVisible(!pcMode);
        const QSignalBlocker b(cameraButton_);
        cameraButton_->setChecked(cameraOn_);
        cameraButton_->setText(cameraOn_ ? tr("Camera On") : tr("Camera Off"));
    }

    if (previewToggle_) {
        previewToggle_->setVisible(pcMode);
    }
    if (previewFrame_) {
        previewFrame_->setVisible(pcMode ? previewEnabled_ : cameraOn_);
    }
    if (previewCanvas_) {
        previewCanvas_->setPlaceholder(
            pcMode ? (!liveActive_
                          ? tr("Tap Live or speak to start Nexa Live on your PC")
                          : (screenBlinded_ ? tr("Screen hidden (Privacy Shield ON)")
                                            : tr("Watching your PC screen live…")))
                   : (cameraOn_ ? tr("Starting phone camera…") : tr("Camera off — tap Camera to share live video")));
    }

    if (muteButton_) {
        const QSignalBlocker b(muteButton_);
        muteButton_->setChecked(micMuted_);
        muteButton_->setText(micMuted_ ? tr("Muted") : tr("Mic"));
    }

    if (tickerStrip_ && tickerLabel_) {
        const bool show = !tickerText_.isEmpty();
        tickerLabel_->setText(tickerText_);
        tickerStrip_->setVisible(show);
    }

    if (doItButton_) {
        const bool show = pcMode && guidedAvailable_ && mode_ == u"guide"_s;
        doItButton_->setVisible(show);
        if (show) {
            doItButton_->setText(guidedLabel_.isEmpty() ? tr("Do it for me")
                                                        : tr("Do it · %1").arg(guidedLabel_));
        }
    }

    if (approvalStrip_) {
        const bool show = pcMode && approvalId_.has_value();
        if (show) {
            approvalTitle_->setText(
                tr("Approval needed · %1").arg(approvalTool_.isEmpty() ? tr("action") : approvalTool_));
            QString detail = approvalSummary_;
            if (!approvalRisk_.isEmpty()) {
                detail = detail.isEmpty() ? approvalRisk_ : u"%1 — %2"_s.arg(detail, approvalRisk_);
            }
            approvalDetail_->setText(detail.isEmpty() ? tr("Confirm this action before Nexa proceeds.") : detail);
        }
        approvalStrip_->setVisible(show);
    }

    if (pausedStrip_) {
        if (paused_) {
            pausedLabel_->setText(pauseReason_.isEmpty() ? tr("Paused") : tr("Paused — %1").arg(pauseReason_));
        }
        pausedStrip_->setVisible(paused_);
    }

    if (talkButton_ && talkHint_) {
        const bool canTalk = pcMode ? voiceAvailable_ : true;
        talkButton_->setVisible(canTalk);
        talkHint_->setVisible(canTalk);
        if (canTalk) {
            if (!pcMode) {
                talkHint_->setText(liveActive_ ? (micMuted_ ? tr("Mic muted · tap to unmute or type")
                                                            : tr("Live voice active · tap to interrupt"))
                                               : (engine_ == u"nexa-ai"_s ? tr("Tap to start Nexa AI Live")
                                                                          : tr("Tap to start direct Phone Live")));
            } else {
                talkHint_->setText(recording_ ? tr("Listening… tap or pause to steer live")
                                              : tr("Tap to talk · Hold for push-to-talk"));
            }
        }
    }

    if (exitButton_) {
        exitButton_->setText(liveActive_ ? tr("Exit") : tr("Start"));
    }
}

void LivePage::submitSteer() {
    if (!steerInput_) return;
    const QString text = steerInput_->text().trimmed();
    if (text.isEmpty()) return;
    steerInput_->clear();
    emit steerSubmitted(text);
}

QColor LivePage::phaseAccent() const {
    if (phaseKey_ == u"watching"_s || phaseKey_ == u"starting"_s) return tokens_.wake;
    if (phaseKey_ == u"listening"_s || recording_) return tokens_.listen;
    if (phaseKey_ == u"thinking"_s) return tokens_.think;
    if (phaseKey_ == u"acting"_s || phaseKey_ == u"approval"_s) return tokens_.act;
    if (phaseKey_ == u"guiding"_s) return tokens_.speak;
    if (phaseKey_ == u"paused"_s || phaseKey_ == u"stopping"_s) return tokens_.error;
    return tokens_.muted;
}

CoreMode LivePage::coreModeForPhase(const QString &phase) const {
    if (phase == u"starting"_s || phase == u"watching"_s) return CoreMode::WakeWord;
    if (phase == u"listening"_s) return CoreMode::Listening;
    if (phase == u"thinking"_s) return CoreMode::Thinking;
    if (phase == u"acting"_s || phase == u"approval"_s) return CoreMode::Acting;
    if (phase == u"guiding"_s) return CoreMode::Speaking;
    if (phase == u"paused"_s || phase == u"stopping"_s) return CoreMode::Offline;
    return CoreMode::Idle;
}

QString LivePage::phaseDisplayText(const QString &phase) const {
    if (phase == u"starting"_s) return tr("Connecting…");
    if (phase == u"watching"_s) return tr("Watching");
    if (phase == u"listening"_s) return tr("Listening");
    if (phase == u"thinking"_s) return tr("Thinking");
    if (phase == u"acting"_s) return tr("Acting");
    if (phase == u"guiding"_s) return tr("Guiding");
    if (phase == u"approval"_s) return tr("Approval");
    if (phase == u"paused"_s) return tr("Paused");
    if (phase == u"stopping"_s) return tr("Stopping…");
    return tr("Live");
}

} // namespace nexa
