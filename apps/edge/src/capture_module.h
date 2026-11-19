#pragma once
#include "frame_buffer.h"
#include "runtime.h"

namespace lingmu {
void run_capture(CamFramePool& frames, Runtime& runtime);
}  // namespace lingmu
