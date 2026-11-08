#pragma once

#include "FrameDescriptor.hpp"

#include <dds/dds.hpp>

namespace lingmu::video {

class DDSFramePublisher {
public:
    DDSFramePublisher();
    // 只提交已经写完的帧描述，不等待订阅者出现或接收确认。
    void publish(const FrameDescriptor& descriptor);
    void log_info() const;

private:
    // 按依赖顺序构造，析构时先释放 writer，最后释放 participant。
    dds::domain::DomainParticipant participant_;
    dds::topic::Topic<FrameDescriptor> topic_;
    dds::pub::Publisher publisher_;
    dds::pub::DataWriter<FrameDescriptor> writer_;
};

}  // namespace lingmu::video
