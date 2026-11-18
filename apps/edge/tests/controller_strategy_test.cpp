#include "control_context.h"
#include "control_math.h"

#include <cmath>
#include <iostream>
#include <stdexcept>

namespace lingmu {

static void require_strategy(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}

static void controller_strategy_test() {
    ControlContext context({{0.2, 2, 4}, {-0.2, 2, 5}, 100000, 50000});
    DetectionResult detection{1, 100, 100, 100, "person",
        {{10, 10, 20, 20, 0.5F}, {70, 60, 90, 80, 0.9F}}};
    context.consume_detection(detection, 100);
    auto velocity = context.execute(100);
    require_strategy(velocity.pan_deg_s == 4 && velocity.tilt_deg_s == -4,
                     "highest confidence person drives saturated P output");
    require_strategy(context.execute(100100).pan_deg_s == 0,
                     "detection expires from capture time");
    detection.capture_timestamp_us = 200;
    context.consume_detection(detection, 150);
    require_strategy(context.execute(100100).pan_deg_s == 0, "future detection ignored");
    detection.capture_timestamp_us = 90;
    context.consume_detection(detection, 100100);
    require_strategy(context.execute(100100).pan_deg_s == 0, "out of order detection ignored");
    require_strategy(calculate_angular_velocity(2, {1, 2, 9}) == 0,
                     "deadzone includes boundary");
    require_strategy(calculate_angular_velocity(-20, {-0.5, 2, 9}) == 9,
                     "negative kp and saturation preserve direction");
    context.reset_inputs(200000);
    detection.capture_timestamp_us = 199999;
    context.consume_detection(detection, 200000);
    require_strategy(context.execute(200000).pan_deg_s == 0,
                     "reset prevents replay of old detection");
}

}  // namespace lingmu

int main() {
    try {
        lingmu::controller_strategy_test();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
