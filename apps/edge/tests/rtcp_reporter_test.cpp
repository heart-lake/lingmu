#include "rtcp_reporter.h"
#include <iostream>
#include <stdexcept>

namespace lingmu {

void check_rtcp(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}
rtc::binary test_rtcp_packet(std::uint16_t sequence) {
    rtc::binary packet(16, std::byte{0});
    packet[0] = std::byte{0x80};
    packet[1] = std::byte{96};
    write_network_integer(packet, 2, sequence, 2);
    write_network_integer(packet, 4, 1234, 4);
    write_network_integer(packet, 8, kVideoSsrc, 4);
    return packet;
}
void test_sender_report_and_nack() {
    RtcpReporter reporter(RtpAnchor{kVideoSsrc, 1000000, 0xfffffff0, 90000});
    reporter.record_sent(test_rtcp_packet(65535));
    reporter.record_sent(test_rtcp_packet(0));
    const auto report = reporter.report(2500000, 1001250000);
    check_rtcp(read_network_integer(report, 1, 1) == 200, "missing RTCP SR");
    check_rtcp(read_network_integer(report, 16, 4) == std::uint32_t(0xfffffff0u + 135000u),
               "SR RTP clock used last packet instead of report time");
    check_rtcp(read_network_integer(report, 8, 4) == 2208989801ULL,
               "incorrect NTP seconds");
    check_rtcp(read_network_integer(report, 12, 4) == 0x40000000,
               "incorrect NTP fraction");
    check_rtcp(read_network_integer(report, 20, 4) == 2 &&
               read_network_integer(report, 24, 4) == 8, "incorrect RTP counters");
    check_rtcp(read_network_integer(report, 29, 1) == 202 &&
               read_network_integer(report, 32, 4) == kVideoSsrc &&
               read_network_integer(report, 36, 1) == 1,
               "missing compound SDES CNAME");
    rtc::binary nack(16, std::byte{0});
    nack[0] = std::byte{0x81};
    nack[1] = std::byte{205};
    write_network_integer(nack, 2, 3, 2);
    write_network_integer(nack, 8, kVideoSsrc, 4);
    write_network_integer(nack, 12, 65535, 2);
    write_network_integer(nack, 14, 1, 2);
    const auto retransmit = reporter.retransmissions(nack);
    check_rtcp(retransmit.size() == 2 && rtp_sequence(retransmit[0]) == 65535 &&
               rtp_sequence(retransmit[1]) == 0, "NACK bitmap failed across sequence wrap");
    for (const auto& packet : retransmit)
        reporter.record_sent(packet, false);
    check_rtcp(read_network_integer(reporter.report(2500000, 1001250000), 20, 4) == 4,
               "retransmissions absent from SR count");
    write_network_integer(nack, 8, 123, 4);
    check_rtcp(reporter.retransmissions(nack).empty(), "NACK for another SSRC was answered");
    nack[2] = std::byte{255};
    bool rejected = false;
    try {
        reporter.retransmissions(nack);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    check_rtcp(rejected, "truncated RTCP accepted");
}

}  // namespace lingmu

int main() {
    try {
        lingmu::test_sender_report_and_nack();
        std::cout << "RTCP timeline and NACK tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
