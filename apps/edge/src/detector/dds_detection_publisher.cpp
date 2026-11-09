#include "dds_detection_publisher.h"

#include "dds_topics.h"
#include "yolov8_postprocess.h"

#include <spdlog/spdlog.h>

namespace lingmu::detector {

DDSDetectionPublisher::DDSDetectionPublisher()
    : participant_(common::kDdsDomainId),
      topic_(participant_, common::kDetectionTopicName),
      publisher_(participant_),
      writer_(publisher_, topic_,
              publisher_.default_datawriter_qos()
                  // 持续发送新结果，允许丢失个别观测，不等待逐帧确认。
                  << dds::core::policy::Reliability::BestEffort()
                  << dds::core::policy::History::KeepLast(1)
                  // 后加入的接收端从新结果开始，不补发旧目标位置。
                  << dds::core::policy::Durability::Volatile()) {}

void DDSDetectionPublisher::publish(const DetectionCandidates& detections, std::uint64_t frame_id,
                                    std::int64_t capture_timestamp_us, std::uint32_t image_width,
                                    std::uint32_t image_height) {
    DetectionResult message(frame_id, capture_timestamp_us, image_width, image_height,
                            detections.target, {});
    message.boxes().reserve(detections.boxes.size());
    for (const auto& box : detections.boxes)
        message.boxes().emplace_back(box.left, box.top, box.right, box.bottom, box.score);

    writer_.write(message);
}

void DDSDetectionPublisher::log_info() const {
    spdlog::info("DDS detection publisher: domain={}, topic={}, "
                 "reliability=best_effort, history=keep_last_1, durability=volatile",
                 common::kDdsDomainId, common::kDetectionTopicName);
}

}  // namespace lingmu::detector
