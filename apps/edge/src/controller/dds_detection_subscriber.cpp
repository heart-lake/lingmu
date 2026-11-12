#include "dds_detection_subscriber.h"

#include "dds_topics.h"

#include <algorithm>
#include <exception>
#include <optional>
#include <spdlog/spdlog.h>

namespace lingmu::controller {

DDSDetectionSubscriber::DDSDetectionSubscriber()
    : participant_(common::kDdsDomainId),
      topic_(participant_, common::kDetectionTopicName),
      subscriber_(participant_),
      reader_(subscriber_, topic_,
              subscriber_.default_datareader_qos()
                  << dds::core::policy::Reliability::BestEffort()
                  // 当前检测覆盖旧结果，控制周期不逐条补处理历史检测。
                  << dds::core::policy::History::KeepLast(1)
                  << dds::core::policy::Durability::Volatile()) {
    reader_.listener(this, dds::core::status::StatusMask::data_available());
}

DDSDetectionSubscriber::~DDSDetectionSubscriber() {
    clear_listeners();
    try {
        // 显式关闭会等待 DDS 在途回调，避免回调持有 reader 最后一个引用
        // 时把底层实体的析构推迟到接收线程。
        reader_.close();
    } catch (const std::exception& error) {
        spdlog::warn("Closing DDS detection subscriber failed: {}", error.what());
    }
}

void DDSDetectionSubscriber::register_listener(Listener& listener) {
    const std::lock_guard<std::mutex> lock(listener_mutex_);
    if (std::find(listeners_.begin(), listeners_.end(), &listener) == listeners_.end())
        listeners_.push_back(&listener);
}

void DDSDetectionSubscriber::unregister_listener(Listener& listener) {
    const std::lock_guard<std::mutex> lock(listener_mutex_);
    listeners_.erase(std::remove(listeners_.begin(), listeners_.end(), &listener),
                     listeners_.end());
}

void DDSDetectionSubscriber::clear_listeners() {
    const std::lock_guard<std::mutex> lock(listener_mutex_);
    listeners_.clear();
}

void DDSDetectionSubscriber::on_data_available(
    dds::sub::DataReader<DetectionResult>& reader) {
    try {
        // 同时串行化取样与回调，避免并发通知把旧检测覆盖到新检测之后。
        std::lock_guard<std::mutex> lock(reader_mutex_);
        std::optional<DetectionResult> latest;
        {
            const auto samples = reader.take();
            for (const auto& sample : samples) {
                // 状态变化通知没有检测数据；复制后再归还 DDS 借出缓冲区。
                if (sample.info().valid())
                    latest = sample.data();
            }
        }
        if (!latest)
            return;

        const std::lock_guard<std::mutex> listener_lock(listener_mutex_);
        for (auto* listener : listeners_) {
            try {
                listener->on_detection(*latest);
            } catch (const std::exception& error) {
                spdlog::warn("DDS detection Listener failed: {}", error.what());
            } catch (...) {
                spdlog::warn("DDS detection Listener failed with an unknown exception");
            }
        }
    } catch (const std::exception& error) {
        spdlog::warn("DDS detection callback failed: {}", error.what());
    } catch (...) {
        spdlog::warn("DDS detection callback failed with an unknown exception");
    }
}

void DDSDetectionSubscriber::log_info() const {
    spdlog::info("DDS detection subscriber: domain={}, topic={}, "
                 "reliability=best_effort, history=keep_last_1, "
                 "durability=volatile",
                 common::kDdsDomainId, common::kDetectionTopicName);
}

}  // namespace lingmu::controller
