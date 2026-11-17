#include "time_sync_channel.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <exception>
#include <optional>
#include <rtc/peerconnection.hpp>
#include <utility>
#include <variant>

namespace lingmu::common {

struct TimeSyncChannel::State {
    std::atomic_bool complete{false};
    // 以下字段仅在 libdatachannel 串行的消息回调内访问。
    bool responded = false;
    std::optional<std::uint32_t> completion_id;
};

namespace {

constexpr std::size_t kRequestSize = 8;
constexpr std::size_t kResponseSize = 24;

std::optional<std::uint64_t> monotonic_microseconds() noexcept {
    timespec time{};
    if (clock_gettime(CLOCK_MONOTONIC, &time) != 0 || time.tv_sec < 0)
        return std::nullopt;

    return static_cast<std::uint64_t>(time.tv_sec) * 1000000 +
           static_cast<std::uint64_t>(time.tv_nsec) / 1000;
}

void write_u64(rtc::binary& message, std::size_t offset, std::uint64_t value) {
    for (std::size_t i = 0; i < 8; ++i)
        message[offset + i] = static_cast<std::byte>(value >> (56 - 8 * i));
}

}  // namespace

TimeSyncChannel::TimeSyncChannel(rtc::PeerConnection& peer)
    : state_(std::make_shared<State>()) {
    rtc::DataChannelInit init;
    init.reliability.unordered = true;
    init.reliability.maxRetransmits = 0;
    channel_ = peer.createDataChannel("time_sync", init);

    // 回调只捕获通道的弱引用，避免引用环，也不访问可先行析构的宿主对象。
    channel_->onMessage([weak_channel = std::weak_ptr<rtc::DataChannel>(channel_),
                        state = state_](rtc::message_variant message) {
        const auto received_us = monotonic_microseconds();
        const auto* request = std::get_if<rtc::binary>(&message);
        if (!request || request->size() != kRequestSize ||
            (*request)[0] != std::byte{1} ||
            (*request)[2] != std::byte{0} || (*request)[3] != std::byte{0})
            return;

        const auto channel = weak_channel.lock();
        if (!channel || !channel->isOpen() || channel->bufferedAmount() != 0)
            return;

        if ((*request)[1] == std::byte{3}) {
            std::uint32_t id = 0;
            for (std::size_t i = 4; i < kRequestSize; ++i)
                id = (id << 8) | std::to_integer<unsigned int>((*request)[i]);
            if (!state->responded || (state->completion_id && *state->completion_id != id))
                return;

            state->completion_id = id;
            auto response = *request;
            response[1] = std::byte{4};
            try {
                channel->send(std::move(response));
                state->complete.store(true);
            } catch (const std::exception&) {
                // 完成通知可用同一编号重试；失败时不首次放行画面。
            }
            return;
        }
        if (!received_us || (*request)[1] != std::byte{1} || state->completion_id)
            return;

        rtc::binary response(kResponseSize);
        std::copy(request->begin(), request->end(), response.begin());
        response[1] = std::byte{2};
        write_u64(response, 8, *received_us);

        const auto sent_us = monotonic_microseconds();
        if (!sent_us)
            return;

        write_u64(response, 16, *sent_us);
        try {
            channel->send(std::move(response));
            state->responded = true;
        } catch (const std::exception&) {
            // 关闭或发送失败视为本次采样丢失，由客户端超时和后续采样处理。
        }
    });
}

bool TimeSyncChannel::is_complete() const noexcept {
    return state_->complete.load();
}

TimeSyncChannel::~TimeSyncChannel() {
    channel_->resetCallbacks();
    try {
        channel_->close();
    } catch (const std::exception&) {
        // 所属 PeerConnection 随后也会关闭，不让退出异常中断其他资源清理。
    }
}

}  // namespace lingmu::common
