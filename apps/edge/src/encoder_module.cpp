#include "encoder_module.h"
#include "config.h"
#include "mpp_encoder.h"

#include <memory>
#include <rtc/h264rtppacketizer.hpp>
#include <spdlog/spdlog.h>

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

void run_encoder(CamFramePool& frames, int consumer_id, RtpPacketPool& packets,
                 RtpTimeline& timeline, Runtime& runtime) {
    const auto& settings = Config::instance().video();
    MppEncoder encoder;
    auto rtp = std::make_shared<rtc::RtpPacketizationConfig>(
        kVideoSsrc, kVideoCname, kVideoPayloadType, kVideoClockRate);
    rtc::H264RtpPacketizer packetizer(rtc::NalUnit::Separator::StartSequence, rtp);

    bool initialized = false;
    std::uint64_t encoded = 0;
    while (!runtime.stopping()) {
        const auto& frame = frames.output_get(consumer_id);
        if (runtime.stopping())
            break;

        const auto metadata = frame.meta;
        if (!initialized) {
            encoder.initialize(settings, metadata);
            encoder.log_info();
            initialized = true;
        }

        encoder.encode_dma_buffer(frame.buf.fd_, frame.buf.length);
        frames.output_put(consumer_id);
        ++encoded;

        const auto& access_unit = encoder.encoded_frame();
        if (access_unit.empty())
            continue;

        timeline.initialize(metadata.capture_timestamp_us, rtp->startTimestamp);
        const auto origin = *timeline.anchor();
        const auto elapsed = static_cast<std::uint64_t>(metadata.capture_timestamp_us -
                                                       origin.capture_timestamp_us);
        rtp->timestamp = origin.rtp_timestamp + static_cast<std::uint32_t>(
            (elapsed / 1000000) * kVideoClockRate +
            (elapsed % 1000000) * kVideoClockRate / 1000000);
        const auto* begin = reinterpret_cast<const std::byte*>(access_unit.data());
        rtc::message_vector messages{rtc::make_message(begin, begin + access_unit.size())};
        packetizer.outgoing(messages, {});
        const bool keyframe = contains_keyframe(access_unit.data(), access_unit.size());
        for (std::size_t i = 0; i < messages.size(); ++i) {
            auto& message = messages[i];
            RtpPacket packet{std::move(static_cast<rtc::binary&>(*message)), metadata.monotonous_id,
                             metadata.capture_timestamp_us, keyframe, i == 0,
                             i + 1 == messages.size()};
            if (runtime.stopping())
                break;
            packets.publish(std::move(packet));
        }
    }
    spdlog::info("Encoder stopped: frames={}", encoded);
}

}  // namespace lingmu
