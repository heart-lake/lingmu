#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace rtc {

class WebSocket;
class WebSocketServer;

}  // namespace rtc

namespace lingmu::common {

// WebSocket 信令传输与信令事件循环：维护单个浏览器连接，解析并校验
// 三种信令消息；网络输入与 post() 提交的任务在同一条事件线程串行执行。
// 不保存协商状态；Listener 接收输入，使用方决定协商编排。
class SignalingServer {
public:
    using Task = std::function<void()>;

    // 回调在信令事件循环线程持监听锁执行；实现应短时、非阻塞。
    // 回调内不能调用本对象的注册、注销或清空 Listener 接口。
    class Listener {
    public:
        virtual ~Listener() = default;
        virtual void on_signaling_request() {}
        virtual void on_signaling_offer(const std::string&) {}
        virtual void on_signaling_answer(const std::string&) {}
    };

    SignalingServer();
    ~SignalingServer();
    SignalingServer(const SignalingServer&) = delete;
    SignalingServer& operator=(const SignalingServer&) = delete;

    // 可注册多个 Listener，重复注册同一对象只保留一次；允许监听期间注册。
    void register_listener(Listener& listener);
    // 只注销指定 Listener，与通知互斥；不能从 Listener 回调内调用。
    // Listener 至少存活到 unregister_listener() 返回。
    void unregister_listener(Listener& listener);
    // 注销全部 Listener 并等待在途回调结束；不能从 Listener 回调内调用。
    void clear_listeners();
    // 开始监听浏览器连接；port 为 0 时由系统分配临时端口。
    void listen(const std::string& bind_address, std::uint16_t port);
    std::uint16_t port() const;
    bool has_browser() const;
    // 线程安全；sdp 为空时记录日志并忽略。
    void send_offer(const std::string& sdp);
    // 把任务投递进事件循环串行执行；队列有界，极端积压时丢最旧任务。
    // 任务引用的对象须存活至任务执行完成。
    void post(Task task);

private:
    void dispatch_message(const std::string& text);
    void enqueue_payload(std::string payload);
    void run_loop();
    void run_sender();
    void drop_browser(std::uint64_t connection_id);
    void notify_listener(const std::function<void(Listener&)>& callback);

    mutable std::mutex mutex_;
    std::condition_variable loop_wake_;
    std::deque<Task> tasks_;
    std::thread loop_;
    std::condition_variable sender_wake_;
    std::deque<std::string> outbound_;
    std::thread sender_;
    std::unique_ptr<rtc::WebSocketServer> ws_server_;
    std::shared_ptr<rtc::WebSocket> socket_;
    std::mutex listener_mutex_;
    std::vector<Listener*> listeners_;
    std::uint64_t browser_connection_id_ = 0;
    std::uint64_t next_connection_id_ = 0;
    bool shutting_down_ = false;
};

}  // namespace lingmu::common
