#include "status_reporter.h"

#include "control_context.h"
#include "peer_connection.h"

#include <nlohmann/json.hpp>

namespace lingmu::controller {

StatusReporter::StatusReporter(PeerConnection& peer_connection,
                               StatusSnapshot& status)
    : peer_connection_(peer_connection), status_(status) {}

void StatusReporter::send_status() {
    const auto mode = status_.mode.load();
    auto message = nlohmann::json{
        {"type", "status"},
        {"mode", mode == ControlStrategy::Mode::Manual ? "MANUAL" : "AUTO"},
        {"stop_active", status_.stop_active.load()},
        {"pan_deg_s", status_.pan_deg_s.load()},
        {"tilt_deg_s", status_.tilt_deg_s.load()},
        {"gimbal_ready", status_.gimbal_ready.load()},
        {"control_rate_hz", status_.control_rate_hz.load()},
        {"updates", status_.updates.load()},
        {"detections_received", status_.detections_received.load()},
        {"detections_accepted", status_.detections_accepted.load()},
    };
    peer_connection_.send_control_message(message.dump());
}

void StatusReporter::send_detection(const DetectionResult& detection) {
    auto boxes = nlohmann::json::array();
    for (const auto& box : detection.boxes()) {
        boxes.push_back({
            {"left", box.left()},
            {"top", box.top()},
            {"right", box.right()},
            {"bottom", box.bottom()},
            {"score", box.score()},
        });
    }
    const auto message = nlohmann::json{
        {"type", "detection"},
        {"frame_id", detection.frame_id()},
        {"capture_timestamp_us", detection.capture_timestamp_us()},
        {"image_width", detection.image_width()},
        {"image_height", detection.image_height()},
        {"target", detection.target()},
        {"boxes", std::move(boxes)},
    };
    peer_connection_.send_control_message(message.dump());
}

}  // namespace lingmu::controller
