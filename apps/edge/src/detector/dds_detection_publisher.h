#pragma once

#include "DetectionResult.hpp"

#include <cstdint>
#include <dds/dds.hpp>

namespace lingmu::detector {

struct DetectionCandidates;

class DDSDetectionPublisher {
public:
    DDSDetectionPublisher();
    // 提交本帧结果，空框列表也发送；不等待订阅者出现或接收确认。
    void publish(const DetectionCandidates& detections, std::uint64_t frame_id,
                 std::int64_t capture_timestamp_us, std::uint32_t image_width,
                 std::uint32_t image_height);
    void log_info() const;

private:
    // 按依赖顺序构造，析构时先释放 writer，最后释放 participant。
    dds::domain::DomainParticipant participant_;
    dds::topic::Topic<DetectionResult> topic_;
    dds::pub::Publisher publisher_;
    dds::pub::DataWriter<DetectionResult> writer_;
};

}  // namespace lingmu::detector
