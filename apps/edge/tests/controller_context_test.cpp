#include "control_context.h"
#include "detection_buffer.h"
#include "manual_control_command.h"

#include <iostream>
#include <stdexcept>

namespace lingmu {

static void require_context(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}

static void controller_context_test() {
    ControlContext context({{0.1, 0, 10}, {0.1, 0, 20}, 100000, 50000});
    require_context(context.mode() == ControlMode::Auto, "starts in AUTO");
    ManualControlCommandBuffer commands;
    commands.publish(parse_control_command(R"({"type":"mode","mode":"manual"})", 100));
    commands.publish(parse_control_command(R"({"type":"stop"})", 101));
    commands.publish(parse_control_command(R"({"type":"manual","pan_deg_s":7,"tilt_deg_s":-30})", 102));
    while (const auto command = commands.take())
        context.apply_command(*command, 200);
    auto velocity = context.execute(200);
    require_context(velocity.pan_deg_s == 7 && velocity.tilt_deg_s == -20,
                    "FIFO stop then manual resumes and clamps at axis limits");
    require_context(context.execute(50102).pan_deg_s == 0, "manual input expires at timeout");
    context.apply_command(parse_control_command(R"({"type":"stop"})", 201), 201);
    require_context(context.execute(202).pan_deg_s == 0, "later STOP takes effect");

    context.reset_inputs(300);
    context.apply_command(parse_control_command(R"({"type":"mode","mode":"auto"})", 250), 350);
    context.apply_command(parse_control_command(R"({"type":"mode","mode":"manual"})", 251), 350);
    context.apply_command(parse_control_command(R"({"type":"manual","pan_deg_s":7,"tilt_deg_s":1})", 252), 350);
    require_context(context.execute(350).pan_deg_s == 0,
                    "queued mode changes cannot revive inputs older than initial link readiness");

    for (std::int64_t i = 0; i < 20; ++i)
        commands.publish(parse_control_command(R"({"type":"stop"})", i));
    require_context(commands.size() == 16 && commands.take()->received_us == 4,
                    "command buffer drops oldest and has no STOP priority");

    context.apply_command(parse_control_command(R"({"type":"mode","mode":"auto"})", 1000), 1000);
    DetectionBuffer detections;
    detections.publish({1, 1001, 100, 100, "person", {{60, 40, 80, 60, 0.9F}}});
    detections.publish({2, 1002, 100, 100, "person", {}});
    std::uint64_t count = 0;
    while (const auto detection = detections.take()) {
        context.consume_detection(*detection, 1003);
        ++count;
        if (count == 1)
            require_context(context.execute(1003).pan_deg_s == 2, "first FIFO detection reaches AUTO");
    }
    require_context(count == 2 && context.execute(1003).pan_deg_s == 0,
                    "empty next detection clears previous target");
}

}  // namespace lingmu

int main() {
    try {
        lingmu::controller_context_test();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
