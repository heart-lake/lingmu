#pragma once
#include "RtpPacket.h"
#include <deque>
#include <vector>
#include <rtc/common.hpp>

namespace lingmu {

std::uint64_t read_network_integer(const rtc::binary& data, std::size_t offset,
                                   std::size_t size);
void write_network_integer(rtc::binary& data, std::size_t offset,
                           std::uint64_t value, std::size_t size);
std::uint16_t rtp_sequence(const rtc::binary& data);

// 服务器线程独占。使用采集锚点推算报告瞬间的 RTP 时钟，避免编码/排队延迟进入映射。
class RtcpReporter final {
public:
    explicit RtcpReporter(RtpAnchor anchor) : anchor_(anchor) {}
    void record_sent(const std::byte* packet, std::size_t size, bool remember = true);
    // 服务器在记录下一个新包前完成本轮重传。
    std::vector<const rtc::binary*> retransmissions(const rtc::binary& feedback, bool& refresh) const;
    rtc::binary report(std::int64_t monotonic_us, std::int64_t unix_us) const;
private:
    RtpAnchor anchor_;
    std::uint32_t packet_count_ = 0;
    std::uint32_t octet_count_ = 0;
    std::deque<rtc::binary> history_;
};

}  // namespace lingmu
