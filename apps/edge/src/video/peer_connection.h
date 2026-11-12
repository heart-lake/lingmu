#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace rtc {

class PeerConnection;
class Track;

}  // namespace rtc

namespace lingmu::video {

// 浏览器视频连接：创建发送 H.264 的轨道并完成一次 offer/answer 协商。
// 协商命令由信令事件循环线程调用；媒体回调在 libdatachannel 线程执行。
// handler 须在协商开始前注册，之后不变；内部互斥保证协商与编码线程
// 的发送接口可安全并发。
class PeerConnection final {
public:
    PeerConnection() = default;
    ~PeerConnection();
    PeerConnection(const PeerConnection&) = delete;
    PeerConnection& operator=(const PeerConnection&) = delete;

    // 协商命令由信令事件循环线程调用，异常由事件循环捕获记录。
    void start_offer();
    void apply_answer(const std::string& sdp);
    // ICE 收集完成后在 libdatachannel 线程回调一次。
    void set_offer_handler(std::function<void(const std::string& sdp)> handler);

    bool is_connected() const noexcept;
    bool take_keyframe_request();
    void send_frame(const std::uint8_t* data, std::size_t size,
                    std::int64_t timestamp_us);

private:
    mutable std::mutex mutex_;
    std::atomic_bool connected_{false};
    std::function<void(const std::string&)> offer_handler_;
    std::shared_ptr<std::atomic_bool> keyframe_requested_ =
        std::make_shared<std::atomic_bool>(false);
    std::shared_ptr<rtc::PeerConnection> peer_;
    std::shared_ptr<rtc::Track> video_track_;
    bool waiting_for_keyframe_ = true;
    std::optional<std::int64_t> timestamp_origin_us_;
    std::optional<std::int64_t> last_timestamp_us_;
    std::uint64_t frames_sent_ = 0;
};

}  // namespace lingmu::video
