#include "dds_frame_publisher.h"

#include "dds_topics.h"

#include <spdlog/spdlog.h>

namespace lingmu::video {

DDSFramePublisher::DDSFramePublisher()
    : participant_(common::kDdsDomainId),
      topic_(participant_, common::kFrameTopicName),
      publisher_(participant_),
      writer_(publisher_, topic_,
              publisher_.default_datawriter_qos()
                  // 允许丢通知；旧帧会被覆盖，实时检测继续等待更新的帧。
                  << dds::core::policy::Reliability::BestEffort()
                  << dds::core::policy::History::KeepLast(1)
                  // 后加入的接收端从新帧开始，不补发历史描述。
                  << dds::core::policy::Durability::Volatile()) {}

void DDSFramePublisher::publish(const FrameDescriptor& descriptor) {
    writer_.write(descriptor);
}

void DDSFramePublisher::log_info() const {
    spdlog::info("DDS frame publisher: domain={}, topic={}, "
                 "reliability=best_effort, history=keep_last_1, durability=volatile",
                 common::kDdsDomainId, common::kFrameTopicName);
}

}  // namespace lingmu::video
