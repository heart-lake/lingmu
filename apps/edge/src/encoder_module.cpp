#include "encoder_module.h"
#include "detection_buffer.h"
#include "mpp_encoder.h"

#include <algorithm>
#include <random>
#include <spdlog/spdlog.h>

namespace lingmu {

static bool is_decodable_keyframe(const std::vector<NALUwithStartCode>& nals) {
    bool idr = false;
    bool sps = false;
    bool pps = false;
    for (const auto& nal : nals) {
        const auto type = nal.nal_header & 31;
        idr |= type == 5;
        sps |= type == 7;
        pps |= type == 8;
    }
    return idr && sps && pps;
}

static void publish_frame(RtpPacketPool& packets, const std::vector<NALUwithStartCode>& nals,
                          std::uint32_t timestamp, std::int64_t capture_us) {
    const bool keyframe = is_decodable_keyframe(nals);
    for (std::size_t i = 0; i < nals.size(); ++i) {
        auto nal = nals[i];
        nal.timestamp = timestamp;
        nal.capture_timestamp_us = capture_us;
        nal.keyframe = keyframe;
        const bool last_nal = i + 1 == nals.size();
        const auto nal_bytes = nal.size - nal.prefix_size;
        if (nal_bytes <= kRtpPayloadCapacity) {
            nal.frame_end = last_nal;
            packets.input_put(nal);
            continue;
        }

        // FU-A 的两个字节引用原来的 NAL 头，分片仅覆盖其后的码流。
        const auto body_size = nal_bytes - 1;
        for (std::size_t offset = 0; offset < body_size; offset += nal.fragment_size) {
            nal.fragment_offset = offset;
            nal.fragment_size = std::min(kRtpPayloadCapacity - 2, body_size - offset);
            nal.frame_end = last_nal && offset + nal.fragment_size == body_size;
            packets.input_put(nal);
        }
    }
}

void run_encoder(MppEncoder& encoder, CamFramePool& cam_frame_pool, int consumer_id,
                 RtpPacketPool& rtp_packet_pool, RtpTimeline& timeline, DetectionRetPool& detections,
                 Runtime& runtime) {
    const std::uint32_t start_timestamp = std::random_device{}();
    const auto max_behind_frames = Config::instance().video().max_behind_frames;
    std::size_t output_slot = 0;
    std::uint64_t encoded = 0;
    std::optional<DetectionResult> result;
    while (!runtime.stopping()) {
        const auto& cam_frame = cam_frame_pool.output_get(consumer_id, max_behind_frames);
        if (cam_frame.buf.fd_ == -1)
            break;
        const auto metadata = cam_frame.meta;
        // 推理可以跳过积压的相机帧。两个消费者各持有自己的读游标。
        while (!result || result->frame_id < metadata.monotonous_id) {
            result = detections.wait();
            if (!result)
                break;
        }
        if (!result) {
            cam_frame_pool.output_put(consumer_id);
            break;
        }
        if (result->frame_id > metadata.monotonous_id) {
            cam_frame_pool.output_put(consumer_id);
            continue;
        }
        rtp_packet_pool.input_get();
        if (runtime.stopping()) {
            cam_frame_pool.output_put(consumer_id);
            break;
        }

        if (timeline.take_keyframe_request())
            encoder.request_keyframe();
        const auto& nals = encoder.encode_dma_buffer(cam_frame.buf.fd_, cam_frame.buf.length,
                                                     output_slot, result->boxes);
        cam_frame_pool.output_put(consumer_id);
        ++encoded;
        if (nals.empty())
            continue;

        timeline.initialize(metadata.capture_timestamp_us, start_timestamp);
        const auto origin = *timeline.anchor();
        const auto elapsed = static_cast<std::uint64_t>(metadata.capture_timestamp_us -
                                                       origin.capture_timestamp_us);
        const auto ticks = (elapsed / 1000000) * kVideoClockRate +
                           (elapsed % 1000000) * kVideoClockRate / 1000000;
        publish_frame(rtp_packet_pool, nals, origin.rtp_timestamp + static_cast<std::uint32_t>(ticks),
                      metadata.capture_timestamp_us);
        output_slot = (output_slot + 1) % rtp_packet_pool.buf_cnt();
    }
    spdlog::info("Encoder stopped: cam_frame_pool={}", encoded);
}

}  // namespace lingmu
