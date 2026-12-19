#pragma once

namespace nexa {

class ICameraSource;
class ToolRegistry;

// Registers `camera_list` and `camera_snapshot` (Facade over ICameraSource). AppController withholds
// `camera_snapshot` whenever Share camera is off so no model can capture a webcam frame unprompted.
void registerCameraTools(ToolRegistry &registry, ICameraSource *camera);

} // namespace nexa
