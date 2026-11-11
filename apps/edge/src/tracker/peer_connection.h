#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace rtc {
class PeerConnection;
class DataChannel;
}  // namespace rtc

namespace lingmu::tracker {

// 主线程管理的一条浏览器控制连接；网络线程回调控制消息，发送接口可跨线程调用。
class PeerConnection {
public:
    using ControlMessageHandler = std::function<void(const std::string&)>;
    using ChannelOpenHandler = std::function<void()>;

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
    // 回调在 libdatachannel 线程执行，须短时、非阻塞，不得销毁本对象。
    void set_control_message_handler(ControlMessageHandler handler);
    void set_channel_open_handler(ChannelOpenHandler handler);
    // 通道未打开或发送失败返回 false；不抛出网络层异常。
    bool send_control_message(const std::string& text);

private:
    std::atomic_bool gathering_complete_{false};
    std::atomic_bool connected_{false};
    std::atomic_bool channel_open_{false};
    ControlMessageHandler control_message_handler_;
    ChannelOpenHandler channel_open_handler_;
    std::shared_ptr<rtc::PeerConnection> peer_;
    std::shared_ptr<rtc::DataChannel> control_channel_;
};

}  // namespace lingmu::tracker
