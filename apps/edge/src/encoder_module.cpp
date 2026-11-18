#include "encoder_module.h"
#include "config.h"
#include "mpp_encoder.h"

#include <memory>
#include <rtc/h264rtppacketizer.hpp>
#include <spdlog/spdlog.h>
#include <stdexcept>

namespace lingmu {

static bool contains_keyframe(const std::uint8_t* data, std::size_t size) {
    bool idr = false;
    bool sps = false;
    bool pps = false;
    for (std::size_t i = 0; i + 3 < size; ++i) {
        if (data[i] != 0 || data[i + 1] != 0)
            continue;
        const std::size_t prefix = data[i + 2] == 1 ? 3 :
            (i + 4 < size && data[i + 2] == 0 && data[i + 3] == 1 ? 4 : 0);
        if (prefix != 0) {
            const auto type = data[i + prefix] & 31;
            idr = idr || type == 5;
            sps = sps || type == 7;
            pps = pps || type == 8;
        }
    }
    return idr && sps && pps;
}

void run_encoder(FrameBuffer& frames, RtpPacketBuffer& packets,
                 RtpTimeline& timeline, Runtime& runtime) {
    const auto& settings = Config::instance().video();
    MppEncoder encoder(settings);
    encoder.log_info();
    auto rtp = std::make_shared<rtc::RtpPacketizationConfig>(
        kVideoSsrc, kVideoCname, kVideoPayloadType, kVideoClockRate);
    rtc::H264RtpPacketizer packetizer(rtc::NalUnit::Separator::StartSequence, rtp);
    FrameMetadata metadata;
    encoder.set_frame_handler([&](const std::uint8_t* data, std::size_t size) {
        timeline.initialize(metadata.capture_timestamp_us, rtp->startTimestamp);
        const auto origin = *timeline.anchor();
        const auto elapsed = static_cast<std::uint64_t>(metadata.capture_timestamp_us -
                                                       origin.capture_timestamp_us);
        rtp->timestamp = origin.rtp_timestamp + static_cast<std::uint32_t>(
            (elapsed / 1000000) * kVideoClockRate +
            (elapsed % 1000000) * kVideoClockRate / 1000000);
        const auto* begin = reinterpret_cast<const std::byte*>(data);
        rtc::message_vector messages{rtc::make_message(begin, begin + size)};
        packetizer.outgoing(messages, [](rtc::message_ptr) {
            throw std::logic_error("RTP packetizer unexpectedly emitted a control packet");
        });
        const bool keyframe = contains_keyframe(data, size);
        for (std::size_t i = 0; i < messages.size(); ++i) {
            auto& message = messages[i];
            RtpPacket packet{std::move(static_cast<rtc::binary&>(*message)), metadata.frame_id,
                             metadata.capture_timestamp_us, keyframe, i == 0,
                             i + 1 == messages.size()};
            if (!packets.publish(std::move(packet)))
                break;
        }
    });
    std::uint64_t encoded = 0;
    std::uint32_t frames_to_skip = 0;
    while (!runtime.stopping()) {
        const auto* frame = frames.read(FrameConsumer::Encoder);
        if (!frame)
            break;
        if (frames_to_skip > 0) {
            frames.increment_encoder_read();
            --frames_to_skip;
            continue;
        }

        metadata = frame->metadata;
        encoder.copy_frame(frame->data);
        frames.increment_encoder_read();
        encoder.encode();
        ++encoded;
        frames_to_skip = settings.step;
    }
    spdlog::info("Encoder stopped: frames={}", encoded);
}

}  // namespace lingmu
