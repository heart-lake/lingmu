#pragma once

#include <cstdint>
#include <string>

namespace lingmu::controller {

class ControlContext;

// 解析浏览器 control DataChannel 的 JSON 消息，写入共享命令与输入缓冲。
// 由 ControlContext 在主线程消费接收缓冲时调用；保留原始接收时间用于超时。
class ControlChannelHandler {
public:
    explicit ControlChannelHandler(ControlContext& context);

    void handle_message(const std::string& text, std::int64_t received_us);

private:
    ControlContext& context_;
};

}  // namespace lingmu::controller
