#include "server_module.h"
#include "config.h"
#include "connection_signaling_server.h"
#include <chrono>

namespace lingmu {

void run_server(RtpPacketPool& packets, RtpTimeline& timeline, Runtime& runtime) {
    const auto& settings = Config::instance().server();
    ConnectionSignalingServer signaling(settings.bind_address, settings.port, timeline);
    while (!runtime.stopping()) {
        signaling.dispatch();
        const auto extension = signaling.playout_delay_id();
        const auto count = packets.water_level();
        for (int i = 0; i < count; ++i) {
            const auto& packet = packets.output_get(0, extension);
            if (!packet.data)
                break;
            signaling.send(packet);
            packets.output_put();
        }
        packets.wait_for_data(std::chrono::milliseconds(4));
    }
}

}  // namespace lingmu
