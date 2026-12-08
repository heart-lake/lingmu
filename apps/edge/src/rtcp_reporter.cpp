#include "rtcp_reporter.h"
#include <algorithm>
#include <cstddef>
#include <string>

namespace lingmu {

static std::uint64_t read_network_integer(const std::byte* data, std::size_t offset,
                                          std::size_t size) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < size; ++i)
        value = (value << 8) | std::to_integer<unsigned>(data[offset + i]);
    return value;
}

std::uint64_t read_network_integer(const rtc::binary& data, std::size_t offset,
                                   std::size_t size) {
    return read_network_integer(data.data(), offset, size);
}

void write_network_integer(rtc::binary& data, std::size_t offset,
                           std::uint64_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i)
        data[offset + i] = std::byte(value >> ((size - 1 - i) * 8));
}

std::uint16_t rtp_sequence(const rtc::binary& data) {
    return static_cast<std::uint16_t>(read_network_integer(data, 2, 2));
}

void RtcpReporter::record_sent(const std::byte* packet, std::size_t size, bool remember) {
    const auto flags = std::to_integer<unsigned>(packet[0]);
    std::size_t header = 12 + (flags & 15) * 4;
    if (flags & 16) {
        const auto words = read_network_integer(packet, header + 2, 2);
        header += 4 + words * 4;
    }
    const auto padding = (flags & 32) ? std::to_integer<unsigned>(packet[size - 1]) : 0;
    ++packet_count_;
    octet_count_ += static_cast<std::uint32_t>(size - header - padding);
    if (remember) {
        if (history_.size() == 512)
            history_.pop_front();
        history_.emplace_back(packet, packet + size);
    }
}

std::vector<const rtc::binary*> RtcpReporter::retransmissions(const rtc::binary& feedback, bool& refresh) const {
    std::vector<const rtc::binary*> result;
    for (std::size_t offset = 0; offset < feedback.size();) {
        if (feedback.size() - offset < 4)
            return {};
        const auto flags = read_network_integer(feedback, offset, 1);
        const auto type = read_network_integer(feedback, offset + 1, 1);
        const auto length = (read_network_integer(feedback, offset + 2, 2) + 1) * 4;
        if ((flags >> 6) != 2 || length > feedback.size() - offset)
            return {};
        std::size_t usable = length;
        if (flags & 32) {
            const auto padding = read_network_integer(feedback, offset + length - 1, 1);
            if (padding == 0 || padding > length - 4)
                return {};
            usable -= padding;
        }
        if (type == 206 && ((flags & 31) == 1 || (flags & 31) == 4))
            refresh = true;
        if (type == 205 && (flags & 31) == 1) {
            if (usable < 16 || (usable - 12) % 4 != 0)
                return {};
            if (read_network_integer(feedback, offset + 8, 4) == anchor_.ssrc) {
                for (std::size_t part = 12; part < usable; part += 4) {
                    const auto pid = read_network_integer(feedback, offset + part, 2);
                    const auto mask = read_network_integer(feedback, offset + part + 2, 2);
                    for (unsigned bit = 0; bit <= 16; ++bit) {
                        if (bit != 0 && !(mask & (1u << (bit - 1))))
                            continue;
                        const auto sequence = static_cast<std::uint16_t>(pid + bit);
                        const auto found = std::find_if(history_.rbegin(), history_.rend(),
                            [sequence](const rtc::binary& packet) {
                                return rtp_sequence(packet) == sequence;
                            });
                        if (found != history_.rend())
                            result.push_back(&*found);
                    }
                }
            }
        }
        offset += length;
    }
    return result;
}

rtc::binary RtcpReporter::report(std::int64_t monotonic_us, std::int64_t unix_us) const {
    const auto elapsed = static_cast<std::uint64_t>(monotonic_us - anchor_.capture_timestamp_us);
    const auto ticks = (elapsed / 1000000) * anchor_.clock_rate +
        (elapsed % 1000000) * anchor_.clock_rate / 1000000;
    const auto seconds = static_cast<std::uint64_t>(unix_us / 1000000) + 2208988800ULL;
    const auto fraction = (static_cast<std::uint64_t>(unix_us % 1000000) << 32) / 1000000;
    const std::string cname = kVideoCname;
    const auto sdes_size = (4 + 4 + 2 + cname.size() + 1 + 3) & ~std::size_t(3);
    rtc::binary data(28 + sdes_size, std::byte{0});
    data[0] = std::byte{0x80};
    data[1] = std::byte{200};
    write_network_integer(data, 2, 6, 2);
    write_network_integer(data, 4, anchor_.ssrc, 4);
    write_network_integer(data, 8, (seconds << 32) | fraction, 8);
    write_network_integer(data, 16, anchor_.rtp_timestamp + static_cast<std::uint32_t>(ticks), 4);
    write_network_integer(data, 20, packet_count_, 4);
    write_network_integer(data, 24, octet_count_, 4);
    data[28] = std::byte{0x81};
    data[29] = std::byte{202};
    write_network_integer(data, 30, sdes_size / 4 - 1, 2);
    write_network_integer(data, 32, anchor_.ssrc, 4);
    data[36] = std::byte{1};
    data[37] = std::byte(cname.size());
    for (std::size_t i = 0; i < cname.size(); ++i)
        data[38 + i] = std::byte(cname[i]);
    return data;
}

}  // namespace lingmu
