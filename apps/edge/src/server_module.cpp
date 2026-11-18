#include "server_module.h"
#include "config.h"
#include "connection_signaling_server.h"
#include "network_events.h"
#include "peer_connection.h"
#include <chrono>
#include <exception>
#include <memory>

namespace lingmu {

void run_server(RtpPacketBuffer& packets, ManualControlCommandBuffer& commands,
                RtpTimeline& timeline, Runtime& runtime, const BufferMonitor& monitor) {
    const auto events = std::make_shared<NetworkEvents>();
    try {
        PeerConnection peer(events, [&commands](const std::string& text, std::int64_t received_us) {
            commands.publish(parse_control_command(text, received_us));
        });
        ConnectionSignalingServer signaling(events, [&peer] { peer.start_offer(); },
            [&peer](const std::string& sdp) { peer.apply_answer(sdp); },
            [&peer] { peer.end_session(); });
        peer.set_offer_handler([&signaling](const std::string& sdp) { signaling.send_offer(sdp); });
        const auto& settings = Config::instance().server();
        signaling.listen(settings.bind_address, settings.port);
        auto next_sample = std::chrono::steady_clock::now();
        while (!runtime.stopping()) {
            events->dispatch();
            const auto now = std::chrono::steady_clock::now();
            if (!runtime.stopping() && now >= next_sample) {
                // 在本轮取走 RTP 包之前采样；迟到时只发送当前水位，不补发旧周期。
                if (peer.is_connected())
                    peer.send_buffer_levels(monitor.sample(network_monotonic_us()));
                next_sample = now + std::chrono::milliseconds(100);
            }
            auto packet = packets.wait_for(std::chrono::milliseconds(1));
            for (std::size_t i = 0; packet && i < RtpPacketBuffer::capacity; ++i) {
                peer.consume_packet(std::move(*packet), timeline);
                packet = i + 1 < RtpPacketBuffer::capacity ? packets.take() : std::nullopt;
            }
            if (!runtime.stopping())
                peer.tick(timeline);
        }
        events->close();
    } catch (...) {
        events->close();
        runtime.fail(std::current_exception());
    }
}

}  // namespace lingmu
