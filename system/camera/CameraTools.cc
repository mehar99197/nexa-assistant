#include "system/camera/CameraTools.h"

#include "core/tools/FunctionTool.h"
#include "core/tools/ToolArguments.h"
#include "core/tools/ToolRegistry.h"
#include "system/camera/CameraCapture.h"

#include <QStringList>

using namespace Qt::StringLiterals;

namespace nexa {

void registerCameraTools(ToolRegistry &registry, ICameraSource *camera) {
    if (!camera) return;

    ToolSpec listSpec{
        u"camera_list"_s,
        u"List the cameras connected to this PC (built-in webcam, USB camera), marking the default one."_s,
        schema::object(),
        false,
    };
    registry.add(FunctionTool::sync(listSpec, [camera](const QJsonObject &) -> Result<ToolResult> {
        const QList<CameraInfo> list = camera->cameras();
        if (list.isEmpty()) return toolargs::text(u"No cameras are connected to this computer."_s);
        QStringList lines;
        lines.reserve(list.size());
        for (const CameraInfo &info : list) {
            QString line = u"• "_s + (info.description.isEmpty() ? info.id : info.description);
            if (!info.position.isEmpty()) line += u" ("_s + info.position + u')';
            if (info.isDefault) line += u" [default]"_s;
            lines.append(line);
        }
        return toolargs::text(u"%1 camera(s) connected:\n%2"_s.arg(list.size()).arg(lines.join(u'\n')));
    }));

    ToolSpec snapSpec{
        u"camera_snapshot"_s,
        u"Capture a single still frame from the user's webcam / PC camera (only available while Share camera is on, "
        "and closes the camera immediately after the shot). Describe only objective visual details visible in the "
        "frame (objects, workspace, documents, lighting, gestures)."_s,
        schema::object({{u"camera"_s, schema::string(u"Optional camera name, id or \"front\" / \"default\""_s)}}),
        false,
    };
    registry.add(std::make_unique<FunctionTool>(
        snapSpec,
        [camera](const QJsonObject &arguments, ITool::Done done) {
            const QString query = arguments.value(u"camera"_s).toString().trimmed();
            camera->capture(query, [done](Result<ICameraSource::Frame> result) {
                if (!result) {
                    done(result.error());
                    return;
                }
                const ICameraSource::Frame &frame = result.value();
                const QString summary = u"Camera snapshot attached from %1 (%2x%3 JPEG)."_s
                                            .arg(frame.cameraName)
                                            .arg(frame.shot.imageSize.width())
                                            .arg(frame.shot.imageSize.height());
                done(ToolResult{summary, ImageAttachment{frame.shot.jpeg, u"image/jpeg"_s}});
            });
        },
        [camera] { camera->cancel(); }));
}

} // namespace nexa
