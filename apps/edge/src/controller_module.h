#pragma once

#include "detection_buffer.h"
#include "manual_control_command.h"
#include "runtime.h"

namespace lingmu {

void run_control(DetectionBuffer& detections, ManualControlCommandBuffer& commands,
                 Runtime& runtime);

}  // namespace lingmu
