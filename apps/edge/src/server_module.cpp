#include "server_module.h"
#include "config.h"
#include "connection_signaling_server.h"
#include "network_events.h"
#include "peer_connection.h"
#include <chrono>
#include <memory>
#include <utility>

namespace lingmu {

void run_server(RtpPacketPool& packets, ManCtlCmdPool& commands,
                DetectionPreviewBuffer& preview_detections,
                RtpTimeline& timeline, Runtime& runtime, const PoolMonitor& monitor) {
    const auto events = std::make_shared<NetworkEvents>();
    PeerConnection peer(events, [&commands](const std::string& text, std::int64_t received_us) {
        if (auto command = parse_control_command(text, received_us))
            commands.publish(std::move(*command));
    });
    ConnectionSignalingServer signaling(events, [&peer] { peer.start_offer(); },
        [&peer](const std::string& sdp) { peer.apply_answer(sdp); },
        [&peer] { peer.end_session(); });
    peer.set_offer_handler([&signaling](const std::string& sdp) { signaling.send_offer(sdp); });
    const auto& settings = Config::instance().server();
    signaling.listen(settings.bind_address, settings.port);
    auto next_sample = std::chrono::steady_clock::now();
    constexpr int max_packets_per_dispatch = 300;
    while (!runtime.stopping()) {
        events->dispatch();
        const auto now = std::chrono::steady_clock::now();
        if (!runtime.stopping() && now >= next_sample) {
            // 在本轮取走 RTP 包之前采样；迟到时只发送当前水位，不补发旧周期。
            if (peer.is_connected())
                peer.send_buffer_levels(monitor.sample(network_monotonic_us()));
            next_sample = now + std::chrono::milliseconds(100);
        }
        const int available = packets.water_level();
        for (int i = 0; i < available && i < max_packets_per_dispatch; ++i) {
            const auto& packet = packets.output_get(0, peer.playout_delay_id());
            if (!packet.data)
                break;
            peer.consume_packet(packet, timeline);
            packets.output_put();
        }
        if (!runtime.stopping()) {
            peer.tick(timeline);
            if (peer.can_send_detection()) {
                if (const auto detection = preview_detections.take())
                    peer.send_detection(*detection);
            }
        }
        if (available == 0)
            runtime.wait_for(std::chrono::milliseconds(1));
    }
    events->close();
}

}  // namespace lingmu
