#include "CamFrame.h"
#include "RtpPacket.h"
#include "mpp_encoder.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <future>
#include <linux/dma-buf.h>
#include <rtc/h264rtpdepacketizer.hpp>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

namespace {

using namespace lingmu;

void sync_buffer(int fd, std::uint64_t flags) {
    dma_buf_sync sync{flags};
    ::ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync);
}

void fill_input(MppBuffer input, unsigned frame, const CamFrameMeta& layout) {
    mpp_buffer_sync_begin(input);
    auto* pixels = static_cast<std::uint8_t*>(mpp_buffer_get_ptr(input));
    for (unsigned y = 0; y < layout.image_height; ++y) {
        for (unsigned x = 0; x < layout.image_width; ++x) {
            const auto offset = y * layout.stride + 2 * x;
            pixels[offset] = (x * y / 7 + frame * x / 17 + y) % 220 + 16;
            pixels[offset + 1] = 128;
        }
    }
    mpp_buffer_sync_end(input);
}

// Exercise FU-A even when the encoder's 1000-byte slices already fit the production budget.
std::vector<NALUwithStartCode> packet_descriptions(const std::vector<NALUwithStartCode>& nals,
                                                    unsigned frame) {
    std::vector<NALUwithStartCode> packets;
    for (auto nal : nals) {
        nal.timestamp = 0xffffe000u + 3000 * frame;
        nal.capture_timestamp_us = 1000000 + frame * 33333;
        nal.keyframe = frame % 6 == 0;
        nal.frame_end = false;
        const auto nal_size = nal.size - nal.prefix_size;
        if (nal_size <= 700) {
            packets.push_back(nal);
            continue;
        }
        const auto body_size = nal_size - 1;
        for (std::size_t offset = 0; offset < body_size; offset += 698) {
            nal.fragment_offset = offset;
            nal.fragment_size = std::min<std::size_t>(698, body_size - offset);
            packets.push_back(nal);
        }
    }
    packets.back().frame_end = true;
    return packets;
}

bool consume_frame(RtpPacketPool& pool, int consumer, std::uint8_t playout_delay_id,
                   const rtc::binary& expected,
                   const std::vector<NALUwithStartCode>& packets, std::byte* dma,
                   rtc::MediaHandler& depacketizer, unsigned& singles, unsigned& fragments) {
    rtc::message_vector messages;
    bool valid = true;
    for (std::size_t i = 0; i < packets.size(); ++i) {
        const auto& packet = pool.output_get(consumer, playout_delay_id);
        const auto& source = packets[i];
        const bool fragmented = source.fragment_size != 0;
        const auto body_offset = source.offset + source.prefix_size +
                                 (fragmented ? 1 + source.fragment_offset : 0);
        const auto body_length = fragmented ? source.fragment_size : source.size - source.prefix_size;
        const auto rtp_header_length = playout_delay_id ? 20u : 12u;
        const auto header_length = rtp_header_length + (fragmented ? 2u : 0u);
        valid &= packet.size == header_length + body_length;
        valid &= packet.frame_start == (i == 0) && packet.keyframe == source.keyframe;
        valid &= packet.capture_timestamp_us == source.capture_timestamp_us;
        valid &= packet.x == (playout_delay_id != 0);
        valid &= packet.data[0] == (playout_delay_id ? std::byte{0x90} : std::byte{0x80});
        if (playout_delay_id) {
            const std::array<std::uint8_t, 8> extension{
                0xbe, 0xde, 0x00, 0x01, static_cast<std::uint8_t>((playout_delay_id << 4) | 2),
                0x00, 0x00, 0x00
            };
            valid &= std::equal(extension.begin(), extension.end(),
                                reinterpret_cast<const std::uint8_t*>(packet.data + 12));
        }
        valid &= packet.payload == reinterpret_cast<const std::uint8_t*>(packet.data + rtp_header_length);
        valid &= bool(std::to_integer<unsigned>(packet.data[1]) & 0x80) == (i + 1 == packets.size());
        valid &= (std::to_integer<unsigned>(packet.data[rtp_header_length]) & 31) ==
                 (fragmented ? 28u : source.nal_header & 31u);

        // Two virtual mappings must see the same encoded byte during the output borrow.
        dma[body_offset] ^= std::byte{0x80};
        valid &= packet.data[header_length] == dma[body_offset];
        dma[body_offset] ^= std::byte{0x80};
        messages.push_back(rtc::make_message(packet.data, packet.data + packet.size));
        pool.output_put(consumer);
        if (fragmented)
            ++fragments;
        else
            ++singles;
    }
    depacketizer.incoming(messages, {});
    return valid && messages.size() == 1 &&
           std::equal(expected.begin(), expected.end(), messages.front()->begin(),
                      messages.front()->end());
}

} // namespace

int main() {
    if (::access("/dev/mpp_service", R_OK | W_OK) != 0 ||
        ::access("/dev/dma_heap/system-uncached", R_OK | W_OK) != 0)
        return 77;

    VideoSettings video{};
    video.bitrate = 3000000;
    video.fps = 30;
    video.gop = 6;
    constexpr CamFrameMeta layout{0, 0, 192, 128, 384, 384 * 128};
    const auto capacity = MppEncoder::output_capacity(layout);
    RtpPacketPool pool(2);
    auto fds = pool.set_pool(2, capacity);
    std::array<std::byte*, 2> aliases{};
    for (std::size_t i = 0; i < aliases.size(); ++i)
        aliases[i] = static_cast<std::byte*>(::mmap(nullptr, capacity, PROT_READ | PROT_WRITE,
                                                     MAP_SHARED, fds[i], 0));
    MppEncoder encoder;
    encoder.initialize(video, layout, fds);
    MppBufferGroup group = nullptr;
    MppBuffer input = nullptr;
    mpp_buffer_group_get_internal(&group, MPP_BUFFER_TYPE_DRM);
    mpp_buffer_get(group, &input, layout.data_size);
    std::array<rtc::H264RtpDepacketizer, 2> receivers;
    unsigned singles = 0, fragments = 0, multi_nal_frames = 0;
    bool valid = true;

    for (unsigned frame = 0; frame < 12; ++frame) {
        const auto slot = frame % aliases.size();
        auto* dma = aliases[slot];
        fill_input(input, frame, layout);
        pool.input_get();
        const auto& nals = encoder.encode_dma_buffer(mpp_buffer_get_fd(input), layout.data_size, slot);
        if (nals.empty())
            return 1;
        multi_nal_frames += nals.size() > 1;

        sync_buffer(fds[slot], DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);
        const auto& last = nals.back();
        const rtc::binary original(dma, dma + last.offset + last.size);
        rtc::binary expected;
        for (const auto& nal : nals) {
            expected.insert(expected.end(), {std::byte{0}, std::byte{0}, std::byte{0}, std::byte{1}});
            expected.insert(expected.end(), dma + nal.offset + nal.prefix_size, dma + nal.offset + nal.size);
        }
        sync_buffer(fds[slot], DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);

        const auto packets = packet_descriptions(nals, frame);
        for (const auto& packet : packets)
            pool.input_put(packet);
        for (int consumer = 0; consumer < 2; ++consumer) {
            const std::uint8_t playout_delay_id = consumer == static_cast<int>(frame % 2) ? 7 : 0;
            valid &= consume_frame(pool, consumer, playout_delay_id, expected, packets, dma,
                                   receivers[consumer], singles, fragments);
            sync_buffer(fds[slot], DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);
            valid &= std::equal(original.begin(), original.end(), dma);
            sync_buffer(fds[slot], DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);
        }
    }

    auto waiting = std::async(std::launch::async, [&pool] { return pool.output_get().data; });
    pool.close();
    valid &= waiting.get() == nullptr;
    for (auto* ptr : aliases)
        ::munmap(ptr, capacity);
    mpp_buffer_put(input);
    mpp_buffer_group_put(group);
    std::printf("12 frames, 2 output slots, 2 consumers: multi-NAL frames=%u, single-NAL "
                "deliveries=%u, FU-A deliveries=%u, playout-delay on/off, DMA alias and byte comparison=%s\n",
                multi_nal_frames, singles, fragments, valid ? "pass" : "fail");
    return valid && singles && fragments && multi_nal_frames ? 0 : 1;
}
