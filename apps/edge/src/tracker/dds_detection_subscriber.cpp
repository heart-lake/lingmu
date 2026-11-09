#include "dds_detection_subscriber.h"

#include "dds_topics.h"

#include <spdlog/spdlog.h>

namespace lingmu::tracker {

DDSDetectionSubscriber::DDSDetectionSubscriber()
    : participant_(common::kDdsDomainId),
      topic_(participant_, common::kDetectionTopicName),
      subscriber_(participant_),
      reader_(subscriber_, topic_,
              subscriber_.default_datareader_qos()
                  << dds::core::policy::Reliability::BestEffort()
                  // 当前检测覆盖旧结果，控制周期不逐条补处理历史检测。
                  << dds::core::policy::History::KeepLast(1)
                  << dds::core::policy::Durability::Volatile()) {}

std::optional<DetectionResult> DDSDetectionSubscriber::take_latest() {
    const auto samples = reader_.take();
    for (const auto& sample : samples) {
        // 状态变化通知没有检测数据；KeepLast(1) 只缓存最新一条检测。
        if (sample.info().valid())
            // 返回消息副本，samples 析构后由 DDS 收回借出的缓冲区。
            return sample.data();
    }
    return std::nullopt;
}

void DDSDetectionSubscriber::log_info() const {
    spdlog::info("DDS detection subscriber: domain={}, topic={}, "
                 "reliability=best_effort, history=keep_last_1, "
                 "durability=volatile",
                 common::kDdsDomainId, common::kDetectionTopicName);
}

}  // namespace lingmu::tracker
