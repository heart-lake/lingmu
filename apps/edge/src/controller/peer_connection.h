#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace rtc {

class DataChannel;
class PeerConnection;

}  // namespace rtc

namespace lingmu::controller {

// 浏览器控制连接：创建可靠有序的 control DataChannel 并完成一次协商。
// 协商命令由使用方串行调用，Listener 回调在 libdatachannel 线程执行。
// 可在线注册多个 Listener；内部互斥保证协商与业务发送可安全并发。
class PeerConnection final {
public:
    class Listener {
    public:
        virtual ~Listener() = default;
        virtual void on_peer_offer(const std::string&) {}
        virtual void on_control_message(const std::string&) {}
        virtual void on_control_channel_open() {}
        virtual void on_control_channel_closed() {}
    };

    PeerConnection() = default;
    ~PeerConnection();
    PeerConnection(const PeerConnection&) = delete;
    PeerConnection& operator=(const PeerConnection&) = delete;

    // 协商命令由使用方串行调用，调用方负责处理异常。
    void start_offer();
    void apply_answer(const std::string& sdp);
    // ICE 完成、通道开闭和控制消息均通知已注册 Listener，重复注册不重复通知。
    // 回调内不能注册、注销或清空 Listener。
    void register_listener(Listener& listener);
    // 只注销指定 Listener，并等待其当前回调返回；不能在回调内调用。
    void unregister_listener(Listener& listener);
    // 清空并等待所有 Listener 回调返回；不能在回调内调用。
    void clear_listeners();

    bool is_connected() const noexcept;
    bool is_channel_open() const noexcept;
    // 通道未打开或发送失败返回 false；不抛出网络层异常。
    bool send_control_message(const std::string& text);

private:
    void notify_listener(const std::function<void(Listener&)>& callback);

    mutable std::mutex mutex_;
    std::mutex listener_mutex_;
    std::vector<Listener*> listeners_;
    std::shared_ptr<rtc::PeerConnection> peer_;
    std::shared_ptr<rtc::DataChannel> control_channel_;
    std::atomic_bool connected_{false};
    std::atomic_bool channel_open_{false};
};

}  // namespace lingmu::controller
