#include "system/a11y/OverlayTools.h"

#include "core/Result.h"
#include "core/tools/FunctionTool.h"
#include "core/tools/ToolArguments.h"
#include "core/tools/ToolRegistry.h"
#include "core/tools/ToolSpec.h"

#include <QColor>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <utility>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

using namespace toolargs;

constexpr int kDefaultTtlMs = 8'000;
constexpr int kMaxTtlMs = 60'000;
constexpr qsizetype kMaxPathPoints = 256;

struct Shared {
    IOverlaySink *sink{nullptr};
    std::function<bool()> allowed;
    std::function<void(const LastGuidedTarget &)> onGuidedTarget;
    std::function<QSize()> imageSizeProvider;
};

QJsonObject numberSchema(const QString &description) {
    return {{u"type"_s, u"number"_s}, {u"description"_s, description}};
}

std::optional<double> doubleArg(const QJsonObject &arguments, const QString &key) {
    const QJsonValue value = arguments.value(key);
    if (value.isDouble()) {
        const double d = value.toDouble();
        return std::isfinite(d) ? std::optional<double>(d) : std::nullopt;
    }
    if (value.isString()) {
        bool ok = false;
        const double d = value.toString().trimmed().toDouble(&ok);
        return (ok && std::isfinite(d)) ? std::optional<double>(d) : std::nullopt;
    }
    return std::nullopt;
}

std::optional<double> doubleFromValue(const QJsonValue &value) {
    if (value.isDouble()) {
        const double d = value.toDouble();
        return std::isfinite(d) ? std::optional<double>(d) : std::nullopt;
    }
    if (value.isString()) {
        bool ok = false;
        const double d = value.toString().trimmed().toDouble(&ok);
        return (ok && std::isfinite(d)) ? std::optional<double>(d) : std::nullopt;
    }
    return std::nullopt;
}

bool inUnitRange(double v) {
    return v >= 0.0 && v <= 1.0;
}

Result<void> checkAccess(const Shared &shared) {
    if (shared.allowed && !shared.allowed()) {
        return Error{ErrorCode::PermissionDenied, u"Live overlay annotations are not enabled right now."_s};
    }
    if (!shared.sink) {
        return Error{ErrorCode::NotSupported, u"The visual overlay is not available."_s};
    }
    return {};
}

QPoint toPixelCenter(QPointF center, bool normalized, QSize refSize) {
    if (normalized && refSize.isValid() && !refSize.isEmpty()) {
        return QPoint(int(std::lround(center.x() * double(refSize.width()))),
                      int(std::lround(center.y() * double(refSize.height()))));
    }
    return QPoint(int(std::lround(center.x())), int(std::lround(center.y())));
}

Result<QList<QPointF>> parsePoints(const QJsonObject &arguments, bool normalized) {
    const QJsonValue raw = arguments.value(u"points"_s);
    if (!raw.isArray()) {
        return Error{ErrorCode::InvalidArgument,
                     u"kind=\"path\" requires a \"points\" array with at least 2 points."_s};
    }
    const QJsonArray arr = raw.toArray();
    if (arr.size() < 2) {
        return Error{ErrorCode::InvalidArgument, u"\"points\" must contain at least 2 points."_s};
    }
    if (arr.size() > kMaxPathPoints) {
        return Error{ErrorCode::InvalidArgument,
                     u"\"points\" may contain at most %1 points."_s.arg(kMaxPathPoints)};
    }

    QList<QPointF> out;
    out.reserve(arr.size());
    for (qsizetype i = 0; i < arr.size(); ++i) {
        const QJsonValue elem = arr.at(i);
        std::optional<double> px;
        std::optional<double> py;
        if (elem.isObject()) {
            const QJsonObject obj = elem.toObject();
            px = doubleArg(obj, u"x"_s);
            py = doubleArg(obj, u"y"_s);
        } else if (elem.isArray()) {
            const QJsonArray pair = elem.toArray();
            if (pair.size() >= 2) {
                px = doubleFromValue(pair.at(0));
                py = doubleFromValue(pair.at(1));
            }
        }
        if (!px || !py) {
            return Error{ErrorCode::InvalidArgument,
                         u"Point %1 in \"points\" must have numeric x and y coordinates."_s.arg(i)};
        }
        if (normalized && (!inUnitRange(*px) || !inUnitRange(*py))) {
            return Error{ErrorCode::InvalidArgument,
                         u"Normalized point %1 must have x and y within 0..1."_s.arg(i)};
        }
        out.append(QPointF(*px, *py));
    }
    return out;
}

void addAnnotateTool(ToolRegistry &registry, const std::shared_ptr<Shared> &shared) {
    const QJsonObject pointsSchema{
        {u"type"_s, u"array"_s},
        {u"description"_s, u"Polyline points for kind=\"path\" (array of {x, y} objects or [x, y] pairs)"_s},
        {u"items"_s,
         schema::object({{u"x"_s, numberSchema(u"X coordinate"_s)}, {u"y"_s, numberSchema(u"Y coordinate"_s)}},
                        {u"x"_s, u"y"_s})},
    };

    ToolSpec spec{
        u"overlay_annotate"_s,
        u"Draw a non-intrusive visual highlight on the user's screen (box, circle, arrow, callout, or freehand path) "
        "to guide their attention. Safe in both Act and Guide modes; clicks always pass through the overlay. "
        "Coordinates are screen pixels by default, or 0..1 fractions when normalized=true."_s,
        schema::object(
            {
                {u"kind"_s, schema::choice(u"Shape to draw on the screen overlay"_s,
                                           {u"box"_s, u"circle"_s, u"arrow"_s, u"callout"_s, u"path"_s})},
                {u"x"_s, numberSchema(u"X coordinate (left for box, center/left for circle, start for arrow, anchor for callout)"_s)},
                {u"y"_s, numberSchema(u"Y coordinate (top for box, center/top for circle, start for arrow, anchor for callout)"_s)},
                {u"w"_s, numberSchema(u"Width (required for box; optional diameter/width for circle)"_s)},
                {u"h"_s, numberSchema(u"Height (required for box; optional diameter/height for circle)"_s)},
                {u"radius"_s, numberSchema(u"Optional radius for circle when w/h are omitted"_s)},
                {u"to_x"_s, numberSchema(u"Target X coordinate for kind=\"arrow\""_s)},
                {u"to_y"_s, numberSchema(u"Target Y coordinate for kind=\"arrow\""_s)},
                {u"points"_s, pointsSchema},
                {u"normalized"_s, schema::boolean(u"True when coordinates are 0..1 fractions of screen size (default false)"_s)},
        {u"space"_s, schema::choice(u"Coordinate space when normalized=false: \"image\" (attached live image pixels, default) or \"screen\""_s,
                                    {u"image"_s, u"screen"_s})},
                {u"label"_s, schema::string(u"Optional floating badge or tooltip text (required for callout)"_s)},
                {u"color"_s, schema::string(u"Optional hex/CSS accent color (e.g. #5BE3D6); omit for active theme accent"_s)},
                {u"ttl_ms"_s, schema::integer(u"Auto-fade lifetime in milliseconds (0 = persistent until cleared; default 8000)"_s,
                                              0, kMaxTtlMs)},
                {u"id"_s, schema::string(u"Optional stable ID to update an existing annotation in place"_s)},
            },
            {u"kind"_s}),
    };
    spec.mutating = false;
    spec.privileged = false;

    registry.add(FunctionTool::sync(spec, [shared](const QJsonObject &arguments) -> Result<ToolResult> {
        if (const Result<void> ok = checkAccess(*shared); !ok) return ok.error();

        const Result<QString> kindRaw = requiredString(arguments, u"kind"_s);
        if (!kindRaw) return kindRaw.error();
        const QString kind = kindRaw.value().toLower();
        if (kind != u"box"_s && kind != u"circle"_s && kind != u"arrow"_s && kind != u"callout"_s
            && kind != u"path"_s) {
            return Error{ErrorCode::InvalidArgument,
                         u"Unsupported overlay kind \"%1\"; use box, circle, arrow, callout, or path."_s.arg(kind)};
        }

        const bool normalized = boolArg(arguments, u"normalized"_s).value_or(false);
        const int ttlMs = qBound(0, intArg(arguments, u"ttl_ms"_s).value_or(kDefaultTtlMs), kMaxTtlMs);

        OverlayAnnotationRequest req;
        req.id = arguments.value(u"id"_s).toString().trimmed();
        req.kind = kind;
        req.normalized = normalized;
        req.ttlMs = ttlMs;
        req.label = arguments.value(u"label"_s).toString().trimmed();
        if (req.label.isEmpty()) {
            req.label = arguments.value(u"text"_s).toString().trimmed();
        }
        const QString rawColor = arguments.value(u"color"_s).toString().trimmed();
        if (!rawColor.isEmpty() && QColor::fromString(rawColor).isValid()) {
            req.colorHex = rawColor;
        }
        const QString space = arguments.value(u"space"_s).toString().trimmed().toLower();
        QSize refSize = shared->sink->overlayScreenSize();
        if (!normalized && space != u"screen"_s && shared->imageSizeProvider) {
            const QSize imgSize = shared->imageSizeProvider();
            if (imgSize.isValid() && !imgSize.isEmpty()) refSize = imgSize;
        }
        req.referenceSize = refSize;

        QPointF targetCenter;

        if (kind == u"box"_s) {
            const std::optional<double> x = doubleArg(arguments, u"x"_s);
            const std::optional<double> y = doubleArg(arguments, u"y"_s);
            const std::optional<double> w = doubleArg(arguments, u"w"_s);
            const std::optional<double> h = doubleArg(arguments, u"h"_s);
            if (!x || !y || !w || !h) {
                return Error{ErrorCode::InvalidArgument,
                             u"kind=\"box\" requires numeric \"x\", \"y\", \"w\", and \"h\"."_s};
            }
            if (*w <= 0.0 || *h <= 0.0) {
                return Error{ErrorCode::InvalidArgument, u"Box \"w\" and \"h\" must be greater than zero."_s};
            }
            if (normalized && (!inUnitRange(*x) || !inUnitRange(*y) || *w > 1.0 || *h > 1.0)) {
                return Error{ErrorCode::InvalidArgument,
                             u"Normalized box coordinates must have x, y in 0..1 and w, h in (0, 1]."_s};
            }
            req.x = *x;
            req.y = *y;
            req.w = *w;
            req.h = *h;
            targetCenter = QPointF(*x + *w * 0.5, *y + *h * 0.5);
        } else if (kind == u"circle"_s) {
            const std::optional<double> x = doubleArg(arguments, u"x"_s);
            const std::optional<double> y = doubleArg(arguments, u"y"_s);
            if (!x || !y) {
                return Error{ErrorCode::InvalidArgument, u"kind=\"circle\" requires numeric \"x\" and \"y\"."_s};
            }
            if (normalized && (!inUnitRange(*x) || !inUnitRange(*y))) {
                return Error{ErrorCode::InvalidArgument, u"Normalized circle \"x\" and \"y\" must be within 0..1."_s};
            }
            const std::optional<double> w = doubleArg(arguments, u"w"_s);
            const std::optional<double> h = doubleArg(arguments, u"h"_s);
            const std::optional<double> radius = doubleArg(arguments, u"radius"_s)
                                                     ? doubleArg(arguments, u"radius"_s)
                                                     : doubleArg(arguments, u"r"_s);
            if ((w && *w <= 0.0) || (h && *h <= 0.0) || (radius && *radius <= 0.0)) {
                return Error{ErrorCode::InvalidArgument, u"Circle size/radius must be greater than zero."_s};
            }
            if (w && h) {
                if (normalized && (*w > 1.0 || *h > 1.0)) {
                    return Error{ErrorCode::InvalidArgument, u"Normalized circle \"w\" and \"h\" must be <= 1."_s};
                }
                req.x = *x;
                req.y = *y;
                req.w = *w;
                req.h = *h;
                targetCenter = QPointF(*x + *w * 0.5, *y + *h * 0.5);
            } else if (w) {
                if (normalized && *w > 1.0) {
                    return Error{ErrorCode::InvalidArgument, u"Normalized circle \"w\" must be <= 1."_s};
                }
                req.x = *x;
                req.y = *y;
                req.w = *w;
                req.h = *w;
                targetCenter = QPointF(*x + *w * 0.5, *y + *w * 0.5);
            } else if (radius) {
                if (normalized && *radius > 1.0) {
                    return Error{ErrorCode::InvalidArgument, u"Normalized circle \"radius\" must be <= 1."_s};
                }
                req.x = *x - *radius;
                req.y = *y - *radius;
                req.w = *radius * 2.0;
                req.h = *radius * 2.0;
                targetCenter = QPointF(*x, *y);
            } else {
                req.x = *x;
                req.y = *y;
                req.toX = *x;
                req.toY = *y;
                targetCenter = QPointF(*x, *y);
            }
        } else if (kind == u"arrow"_s) {
            const std::optional<double> x = doubleArg(arguments, u"x"_s);
            const std::optional<double> y = doubleArg(arguments, u"y"_s);
            const std::optional<double> toX = doubleArg(arguments, u"to_x"_s)
                                                  ? doubleArg(arguments, u"to_x"_s)
                                                  : doubleArg(arguments, u"toX"_s);
            const std::optional<double> toY = doubleArg(arguments, u"to_y"_s)
                                                  ? doubleArg(arguments, u"to_y"_s)
                                                  : doubleArg(arguments, u"toY"_s);
            if (!x || !y || !toX || !toY) {
                return Error{ErrorCode::InvalidArgument,
                             u"kind=\"arrow\" requires numeric \"x\", \"y\", \"to_x\", and \"to_y\"."_s};
            }
            if (normalized && (!inUnitRange(*x) || !inUnitRange(*y) || !inUnitRange(*toX) || !inUnitRange(*toY))) {
                return Error{ErrorCode::InvalidArgument,
                             u"Normalized arrow coordinates must be within 0..1."_s};
            }
            req.x = *x;
            req.y = *y;
            req.toX = *toX;
            req.toY = *toY;
            // The arrowhead points directly at the target control.
            targetCenter = QPointF(*toX, *toY);
        } else if (kind == u"callout"_s) {
            const std::optional<double> x = doubleArg(arguments, u"x"_s);
            const std::optional<double> y = doubleArg(arguments, u"y"_s);
            if (!x || !y) {
                return Error{ErrorCode::InvalidArgument, u"kind=\"callout\" requires numeric \"x\" and \"y\"."_s};
            }
            if (req.label.isEmpty()) {
                return Error{ErrorCode::InvalidArgument, u"kind=\"callout\" requires a non-empty \"label\"."_s};
            }
            if (normalized && (!inUnitRange(*x) || !inUnitRange(*y))) {
                return Error{ErrorCode::InvalidArgument, u"Normalized callout \"x\" and \"y\" must be within 0..1."_s};
            }
            req.x = *x;
            req.y = *y;
            req.toX = *x;
            req.toY = *y;
            targetCenter = QPointF(*x, *y);
        } else {
            const Result<QList<QPointF>> pts = parsePoints(arguments, normalized);
            if (!pts) return pts.error();
            req.points = pts.value();
            double minX = std::numeric_limits<double>::infinity();
            double minY = std::numeric_limits<double>::infinity();
            double maxX = -std::numeric_limits<double>::infinity();
            double maxY = -std::numeric_limits<double>::infinity();
            for (const QPointF &pt : req.points) {
                minX = std::min(minX, pt.x());
                minY = std::min(minY, pt.y());
                maxX = std::max(maxX, pt.x());
                maxY = std::max(maxY, pt.y());
            }
            targetCenter = QPointF((minX + maxX) * 0.5, (minY + maxY) * 0.5);
        }

        shared->sink->addAnnotation(req);

        const QPoint pixelCenter = toPixelCenter(targetCenter, normalized, req.referenceSize);
        if (shared->onGuidedTarget) {
            shared->onGuidedTarget(LastGuidedTarget{
                .center = pixelCenter,
                .referenceSize = req.referenceSize,
                .label = req.label,
                .kind = req.kind,
            });
        }

        QString summary = u"Displayed %1 overlay at (%2, %3)"_s.arg(req.kind).arg(pixelCenter.x()).arg(pixelCenter.y());
        if (!req.label.isEmpty()) summary += u" labeled \"%1\""_s.arg(req.label);
        if (!req.id.isEmpty()) summary += u" [id=%1]"_s.arg(req.id);
        summary += u"."_s;
        return text(summary);
    }));
}

void addClearTool(ToolRegistry &registry, const std::shared_ptr<Shared> &shared) {
    ToolSpec spec{
        u"overlay_clear"_s,
        u"Clear all active visual guide annotations (boxes, circles, arrows, callouts, paths) from the screen overlay."_s,
        schema::object(),
    };
    spec.mutating = false;
    spec.privileged = false;

    registry.add(FunctionTool::sync(spec, [shared](const QJsonObject &) -> Result<ToolResult> {
        if (const Result<void> ok = checkAccess(*shared); !ok) return ok.error();
        shared->sink->clearAnnotations();
        return text(u"Cleared all overlay annotations."_s);
    }));
}

} // namespace

void registerOverlayTools(ToolRegistry &registry, IOverlaySink *sink,
                          std::function<bool()> allowed,
                          std::function<void(const LastGuidedTarget &)> onGuidedTarget,
                          std::function<QSize()> imageSizeProvider) {
    auto shared = std::make_shared<Shared>();
    shared->sink = sink;
    shared->allowed = std::move(allowed);
    shared->onGuidedTarget = std::move(onGuidedTarget);
    shared->imageSizeProvider = std::move(imageSizeProvider);
    addAnnotateTool(registry, shared);
    addClearTool(registry, shared);
}

} // namespace nexa
