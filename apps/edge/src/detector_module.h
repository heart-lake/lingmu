#pragma once

#include "CamFrame.h"
#include "detection_buffer.h"
#include "runtime.h"

namespace lingmu {

void run_inference(CamFramePool& frames, int consumer_id, const CamFrameMeta& layout,
                   DetectionRetPool& detections, DetectionPreviewBuffer& preview_detections,
                   Runtime& runtime);

}  // namespace lingmu
