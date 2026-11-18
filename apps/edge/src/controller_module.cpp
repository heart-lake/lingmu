#include "controller_module.h"

#include "config.h"
#include "control_context.h"
#include "gimbal.h"

#include <chrono>
#include <exception>
#include <spdlog/spdlog.h>

namespace lingmu {

void run_control(DetectionBuffer& detections, ManualControlCommandBuffer& commands,
                 Runtime& runtime) {
    auto& config = Config::instance();
    auto& gimbal = Gimbal::instance(config.gimbal(), [&runtime](const GimbalError& error) {
        runtime.fail("Gimbal failed: " + error.message);
    });
    try {
        ControlContext context(config.control_parameters(), control_monotonic_us());
        auto generation = gimbal.status().input_generation;
        auto next = std::chrono::steady_clock::now();
        const auto period = std::chrono::microseconds(config.control_period_us());
        while (!runtime.stopping()) {
            const auto now_us = control_monotonic_us();
            const auto state = gimbal.status();
            if (state.input_generation != generation) {
                generation = state.input_generation;
                context.reset_inputs(now_us);
            }
            // 每次最多取一个容量，生产者持续入队也不会推迟周期控制输出。
            for (std::size_t count = 0; count < ManualControlCommandBuffer::capacity; ++count) {
                const auto command = commands.take();
                if (!command)
                    break;
                if (command->type == ManualControlCommandType::SetParameters)
                    config.update_parameters(command->parameters);
                context.apply_command(*command, control_monotonic_us());
            }
            context.parameters = config.control_parameters();
            for (std::size_t count = 0; count < DetectionBuffer::capacity; ++count) {
                const auto detection = detections.take();
                if (!detection)
                    break;
                context.consume_detection(*detection, control_monotonic_us());
            }
            const auto velocity = context.execute(control_monotonic_us());
            if (!runtime.stopping() && state.ready)
                gimbal.set_velocity(velocity.pan_deg_s, velocity.tilt_deg_s, generation);
            next += period;
            const auto now = std::chrono::steady_clock::now();
            if (now >= next)
                next = now + period;
            runtime.wait_for(next - now);
        }
    } catch (...) {
        runtime.fail(std::current_exception());
    }
    gimbal.shutdown();
    spdlog::info("Control thread stopped");
}

}  // namespace lingmu
