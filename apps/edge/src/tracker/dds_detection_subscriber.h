#pragma once

#include "DetectionResult.hpp"

#include <dds/dds.hpp>
#include <optional>

namespace lingmu::tracker {

class DDSDetectionSubscriber {
public:
    DDSDetectionSubscriber();
    // 取走已到达的最新检测；没有有效消息时返回 nullopt，不等待新消息。
    std::optional<DetectionResult> take_latest();
    void log_info() const;

private:
    // 按依赖顺序构造，析构时先释放 reader，最后释放 participant。
    dds::domain::DomainParticipant participant_;
    dds::topic::Topic<DetectionResult> topic_;
    dds::sub::Subscriber subscriber_;
    dds::sub::DataReader<DetectionResult> reader_;
};

}  // namespace lingmu::tracker
