#pragma once

#include "FrameDescriptor.hpp"

#include <atomic>
#include <cstddef>
#include <dds/dds.hpp>
#include <optional>

namespace lingmu::detector {

class DDSFrameSubscriber {
public:
    DDSFrameSubscriber();
    // 等待最新的帧描述；没有通知时继续等待，收到停止请求时返回 nullopt。
    std::optional<FrameDescriptor> next_frame(const std::atomic_bool& stop_requested);
    void log_info() const;
    void log_frame(const FrameDescriptor& frame_desc, std::size_t copied_bytes) const;

private:
    // 按依赖顺序构造，析构时先释放等待集合和条件，再释放 reader。
    dds::domain::DomainParticipant participant_;
    dds::topic::Topic<FrameDescriptor> topic_;
    dds::sub::Subscriber subscriber_;
    dds::sub::DataReader<FrameDescriptor> reader_;
    dds::sub::cond::ReadCondition data_ready_;
    dds::core::cond::WaitSet waitset_;
};

}  // namespace lingmu::detector
