#include "buffer_monitor.h"

#include <array>
#include <cassert>
#include <iostream>
#include <nlohmann/json.hpp>
#include <type_traits>

using namespace lingmu;

static_assert(std::is_same_v<decltype(BufferMonitor::frames), const FrameBuffer&>);
static_assert(std::is_same_v<decltype(BufferMonitor::rtp_packets), const RtpPacketBuffer&>);
static_assert(std::is_same_v<decltype(BufferMonitor::detections), const DetectionBuffer&>);
static_assert(std::is_same_v<decltype(BufferMonitor::manual_commands), const ManualControlCommandBuffer&>);

int main() {
    FrameBuffer frames(2, 2);
    RtpPacketBuffer packets;
    DetectionBuffer detections;
    ManualControlCommandBuffer commands;
    const BufferMonitor monitor{frames, packets, detections, commands};
    const auto empty = nlohmann::json::parse(monitor.sample(100));
    assert(empty.at("type") == "buffer_levels" && empty.at("version") == 1);
    assert(empty.at("timestamp_us") == 100 && empty.at("buffers").size() == 4);
    for (const auto& level : empty.at("buffers"))
        assert(level.at("size") == 0);
    assert(empty.at("buffers").at("frames").at("capacity") == 300);
    assert(empty.at("buffers").at("rtp_packets").at("capacity") == 300);
    assert(empty.at("buffers").at("detections").at("capacity") == 16);
    assert(empty.at("buffers").at("manual_commands").at("capacity") == 16);

    const std::array<std::uint8_t, 8> pixels{};
    assert(frames.write(1, 101, pixels.data(), pixels.size()));
    assert(nlohmann::json::parse(monitor.sample(150)).at("buffers").at("frames").at("size") == 0);
    assert(frames.increment_write());
    const auto* encoder = frames.read(FrameConsumer::Encoder);
    const auto* detector = frames.read(FrameConsumer::Detector);
    assert(encoder && detector && encoder == detector);
    assert(encoder->metadata.frame_id == 1);
    for (std::uint64_t id = 1; id <= RtpPacketBuffer::capacity + 4; ++id) {
        RtpPacket packet;
        packet.frame_id = id;
        assert(packets.publish(std::move(packet)));
    }
    DetectionResult result;
    result.frame_id = 1;
    assert(detections.publish(std::move(result)));
    assert(commands.publish({ManualControlCommandType::Stop}));
    const auto levels = nlohmann::json::parse(monitor.sample(200));
    assert(levels.at("buffers").at("frames").at("size") == 1);
    assert(levels.at("buffers").at("rtp_packets").at("size") == RtpPacketBuffer::capacity);
    assert(levels.at("buffers").at("detections").at("size") == 1);
    assert(levels.at("buffers").at("manual_commands").at("size") == 1);
    assert(nlohmann::json::parse(monitor.sample(200)) == levels);

    // 采样不推进任何读游标；只有两个消费者都完成读取，帧水位才下降。
    assert(encoder->metadata.frame_id == 1 && detector->metadata.frame_id == 1);
    assert(frames.increment_encoder_read());
    const auto partial = nlohmann::json::parse(monitor.sample(250));
    assert(partial.at("buffers").at("frames").at("size") == 1);
    assert(detector->metadata.frame_id == 1);
    assert(frames.increment_detector_read());
    const auto packet = packets.take();
    const auto detection = detections.take();
    const auto command = commands.take();
    assert(packet && packet->frame_id == 5);
    assert(detection && detection->frame_id == 1);
    assert(command && command->type == ManualControlCommandType::Stop);
    const auto updated = nlohmann::json::parse(monitor.sample(300));
    assert(updated.at("buffers").at("frames").at("size") == 0);
    assert(updated.at("buffers").at("rtp_packets").at("size") == RtpPacketBuffer::capacity - 1);
    assert(updated.at("buffers").at("detections").at("size") == 0);
    assert(updated.at("buffers").at("manual_commands").at("size") == 0);
    std::cout << "Read-only buffer watermarks and monitoring message verified\n";
}
