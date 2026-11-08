#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>

namespace rtc {
class PeerConnection;
class Track;
}  // namespace rtc

namespace lingmu {

// 由 video 主线程管理的一条视频连接，负责生成 offer 并应用浏览器的 answer。
class VideoPeerConnection {
public:
    VideoPeerConnection() = default;
    ~VideoPeerConnection();
    VideoPeerConnection(const VideoPeerConnection&) = delete;
    VideoPeerConnection& operator=(const VideoPeerConnection&) = delete;

    // 创建发送 H.264 的连接并开始收集候选；重复请求不创建第二条连接。
    void request_offer();
    // 主线程轮询；收集完成后只返回一次 offer payload，交给信令客户端发送。
    std::optional<nlohmann::json> take_offer();
    void apply_answer(const std::string& sdp);
    bool take_keyframe_request();
    void send_frame(const std::uint8_t* data, std::size_t size, std::int64_t timestamp_us);

private:
    std::atomic_bool gathering_complete_{false};
    std::shared_ptr<std::atomic_bool> keyframe_requested_ =
        std::make_shared<std::atomic_bool>(false);
    std::shared_ptr<rtc::PeerConnection> peer_;
    std::shared_ptr<rtc::Track> video_track_;
    bool waiting_for_keyframe_ = true;
    std::optional<std::int64_t> timestamp_origin_us_;
    std::optional<std::int64_t> last_timestamp_us_;
    std::uint64_t frames_sent_ = 0;
};

}  // namespace lingmu
