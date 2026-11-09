#include "dds_frame_subscriber.h"

#include "dds_topics.h"

#include <spdlog/spdlog.h>

namespace lingmu::detector {
namespace {

// 等待消息期间定期检查停止标志，避免没有 video 时无法响应 Ctrl+C。
constexpr int kStopCheckIntervalMs = 100;

}  // namespace

DDSFrameSubscriber::DDSFrameSubscriber()
    : participant_(common::kDdsDomainId),
      topic_(participant_, common::kFrameTopicName),
      subscriber_(participant_),
      reader_(subscriber_, topic_,
              subscriber_.default_datareader_qos()
                  << dds::core::policy::Reliability::BestEffort()
                  << dds::core::policy::History::KeepLast(1)
                  << dds::core::policy::Durability::Volatile()),
      data_ready_(reader_, dds::sub::status::DataState::any()) {
    // ReadCondition 表示 reader 有可取的数据；WaitSet 在条件成立前等待。
    waitset_.attach_condition(data_ready_);
}

std::optional<FrameDescriptor> DDSFrameSubscriber::next_frame(
    const std::atomic_bool& stop_requested) {
    const auto timeout = dds::core::Duration::from_millisecs(kStopCheckIntervalMs);
    while (!stop_requested.load()) {
        try {
            waitset_.wait(timeout);
        } catch (const dds::core::TimeoutError&) {
            // 没有通知是正常空闲状态；回到循环检查停止标志。
            continue;
        }
        const auto samples = reader_.take();
        for (const auto& sample : samples) {
            // DDS 也会返回实例状态变化的通知，这类通知没有有效的帧描述。
            if (sample.info().valid())
                // 复制消息值；samples 离开作用域后，DDS 收回内部消息缓冲区。
                return sample.data();
        }
    }
    return std::nullopt;
}

void DDSFrameSubscriber::log_info() const {
    spdlog::info("DDS frame subscriber: domain={}, topic={}, "
                 "reliability=best_effort, history=keep_last_1, durability=volatile",
                 common::kDdsDomainId, common::kFrameTopicName);
}

void DDSFrameSubscriber::log_frame(const FrameDescriptor& frame_desc,
                                  std::size_t copied_bytes) const {
    spdlog::debug("Shared frame: frame_id={}, slot={}, image={}x{}, format=YUYV, "
                  "stride={}, bytes={}, capture_timestamp_us={}",
                  frame_desc.frame_id(), frame_desc.slot_index(),
                  frame_desc.image_width(), frame_desc.image_height(),
                  frame_desc.stride(), copied_bytes, frame_desc.capture_timestamp_us());
}

}  // namespace lingmu::detector
