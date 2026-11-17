#pragma once

#include <memory>

namespace rtc {

class DataChannel;
class PeerConnection;

}  // namespace rtc

namespace lingmu::common {

// 在传入的 PeerConnection 首次生成 offer 前创建 time_sync：无序、零重传。
// 每条消息是定长二进制，所有多字节整数使用大端序：
// 请求 8 字节：version:u8=1, type:u8=1, reserved:u16=0, request_id:u32。
// 响应 24 字节：同一头部但 type=2，再接 t2_us:u64、t3_us:u64。
// 客户端整轮校时成功后发送 8 字节 type=3，request_id 为完成通知编号。
// Edge 返回 8 字节 type=4 确认后放行视频；同编号重复通知仅重发确认。
// 完成后不再回应校时请求；新连接才能进行下一次启动校时。
// t2/t3 分别为回调入口和发送前的 CLOCK_MONOTONIC 微秒时间；不修改系统时钟。
// 前端持有 t1/t4，以 edge_ms = client_performance_ms + offset_ms 进行映射。
// 响应直接在通道回调中完成，不经过业务队列；不支持的报文直接丢弃。
class TimeSyncChannel final {
public:
    explicit TimeSyncChannel(rtc::PeerConnection& peer);
    ~TimeSyncChannel();
    TimeSyncChannel(const TimeSyncChannel&) = delete;
    TimeSyncChannel& operator=(const TimeSyncChannel&) = delete;

    bool is_complete() const noexcept;

private:
    struct State;
    std::shared_ptr<State> state_;
    std::shared_ptr<rtc::DataChannel> channel_;
};

}  // namespace lingmu::common
