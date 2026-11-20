#include "capture_module.h"
#include "camera.h"

#include <spdlog/spdlog.h>

namespace lingmu {

void run_capture(Camera& camera, Runtime& runtime) {
    camera.start();
    while (!runtime.stopping())
        camera.output_block();

    spdlog::info("Capture stopped");
}

}  // namespace lingmu
