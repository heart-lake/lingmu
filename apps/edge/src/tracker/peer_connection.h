#pragma once

#include <atomic>
#include <memory>
#include <optional>
#include <string>

namespace rtc {
class PeerConnection;
class DataChannel;
}  // namespace rtc

namespace lingmu::tracker {

// 主线程管理的一条浏览器控制连接；当前只建立通道，不处理控制业务。
class PeerConnection {
public:
    PeerConnection() = default;
    ~PeerConnection();
    PeerConnection(const PeerConnection&) = delete;
    PeerConnection& operator=(const PeerConnection&) = delete;

    // 创建可靠、有序的 control 通道并生成 offer；重复请求复用本次连接。
    void apply_offer();
    // ICE 收集完成后仅返回一次完整 SDP，由信令客户端发送。
    std::optional<std::string> take_offer();
    void apply_answer(const std::string& sdp);
    bool is_connected() const noexcept;
    bool is_channel_open() const noexcept;

private:
    std::atomic_bool gathering_complete_{false};
    std::atomic_bool connected_{false};
    std::atomic_bool channel_open_{false};
    std::shared_ptr<rtc::PeerConnection> peer_;
    std::shared_ptr<rtc::DataChannel> control_channel_;
};

}  // namespace lingmu::tracker
