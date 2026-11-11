#pragma once

#include "control_context.h"

#include <string>

namespace lingmu::tracker {

// 解析浏览器 control DataChannel 的 JSON 消息，写入共享命令与输入缓冲。
// handle_message 在 libdatachannel 线程执行；解析失败只记录日志，不断开连接。
class ControlChannelHandler {
public:
    ControlChannelHandler(CommandBuffer& commands,
                          ManualInputBuffer& manual_inputs,
                          std::atomic_bool& stop_active);

    void handle_message(const std::string& text);

private:
    CommandBuffer& commands_;
    ManualInputBuffer& manual_inputs_;
    std::atomic_bool& stop_active_;
};

}  // namespace lingmu::tracker
