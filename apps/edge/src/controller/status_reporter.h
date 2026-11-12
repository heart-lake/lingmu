#pragma once

#include "DetectionResult.hpp"

namespace lingmu::controller {

class PeerConnection;
struct StatusSnapshot;

// 把共享状态快照与检测帧组装成 JSON，经 control DataChannel 发送给浏览器。
// 发送接口可从任意线程调用；通道未打开时丢弃本次消息。
class StatusReporter {
public:
    StatusReporter(PeerConnection& peer_connection, StatusSnapshot& status);

    void send_status();
    void send_detection(const DetectionResult& detection);

private:
    PeerConnection& peer_connection_;
    StatusSnapshot& status_;
};

}  // namespace lingmu::controller
