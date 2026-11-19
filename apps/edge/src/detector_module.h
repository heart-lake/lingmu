#pragma once
#include "detection_buffer.h"
#include "frame_buffer.h"
#include "runtime.h"

namespace lingmu {
void run_inference(CamFramePool& frames, DetectionRetPool& detections, Runtime& runtime);
}  // namespace lingmu
