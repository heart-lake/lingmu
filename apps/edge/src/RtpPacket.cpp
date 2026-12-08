#include "RtpPacket.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cstring>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <random>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace lingmu {
namespace {
constexpr std::size_t header_size = 12;

void sync_cpu(int fd, std::uint64_t flags) {
    dma_buf_sync sync{};
    sync.flags = flags | DMA_BUF_SYNC_RW;
    ::ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync);
}
}  // namespace

RtpPacketPool::RtpPacketPool(std::size_t consumers)
    : readers_(consumers), sequence_(static_cast<std::uint16_t>(std::random_device{}())) {}

RtpPacketPool::~RtpPacketPool() {
    for (const auto& slot : slots_) {
        ::munmap(slot.mapping, mapping_size_);
        ::close(slot.fd);
    }
}

std::vector<int> RtpPacketPool::set_pool(int buf_cnt, int len) {
    page_size_ = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
    const auto dma_size = (len + page_size_ - 1) / page_size_ * page_size_;
    mapping_size_ = page_size_ + dma_size;
    const int heap = ::open("/dev/dma_heap/system-uncached", O_RDWR | O_CLOEXEC);
    std::vector<int> fds;
    slots_.resize(buf_cnt);
    for (auto& slot : slots_) {
        dma_heap_allocation_data allocation{};
        allocation.len = dma_size;
        allocation.fd_flags = O_RDWR | O_CLOEXEC;
        ::ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &allocation);
        slot.fd = static_cast<int>(allocation.fd);
        slot.mapping = static_cast<std::uint8_t*>(::mmap(nullptr, mapping_size_,
            PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        // 固定映射只替换上面已经预留的区域；前一页仍可写入 RTP 头。
        ::mmap(slot.mapping + page_size_, dma_size, PROT_READ | PROT_WRITE,
               MAP_SHARED | MAP_FIXED, slot.fd, 0);
        fds.push_back(slot.fd);
    }
    ::close(heap);
    return fds;
}

int RtpPacketPool::water_level(std::size_t* capacity) const {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (capacity)
        *capacity = packet_capacity_;
    return closed_ ? 0 : static_cast<int>(readers_.front().pending);
}

void RtpPacketPool::wait_for_data(std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(mutex_);
    changed_.wait_for(lock, timeout, [&] { return closed_ || readers_.front().pending != 0; });
}

void RtpPacketPool::input_get() {
    std::unique_lock<std::mutex> lock(mutex_);
    auto& slot = slots_[write_slot_];
    changed_.wait(lock, [&] { return closed_ || slot.readers == 0; });
    if (!closed_)
        slot.parts.clear();
}

void RtpPacketPool::input_put(const NALUwithStartCode& nal) {
    auto& slot = slots_[write_slot_];
    const auto address = reinterpret_cast<std::uintptr_t>(nal.data);
    if (slot.parts.empty())
        producer_base_ = address - nal.offset;
    Part part{};
    part.body_offset = address - producer_base_ + nal.prefix_size;
    part.body_size = nal.size - nal.prefix_size;
    part.sequence = sequence_++;
    if (nal.fragment_size) {
        part.body_offset += 1 + nal.fragment_offset;
        part.body_size = nal.fragment_size;
        part.fu_indicator = (nal.nal_header & 0xe0) | 28;
        part.fu_header = nal.nal_header & 31;
        if (nal.fragment_offset == 0)
            part.fu_header |= 0x80;
        if (nal.fragment_offset + nal.fragment_size == nal.size - nal.prefix_size - 1)
            part.fu_header |= 0x40;
    }
    slot.parts.push_back(part);
    if (!nal.frame_end)
        return;

    std::unique_lock<std::mutex> lock(mutex_);
    // 即使单个 IDR 超过平时的队列容量，也可以在旧包排空后一次发布。
    const auto count = slot.parts.size();
    packet_capacity_ = std::max(packet_capacity_, count);
    changed_.wait(lock, [&] {
        return closed_ || std::all_of(readers_.begin(), readers_.end(),
            [&](const Reader& reader) { return reader.pending + count <= packet_capacity_; });
    });
    if (closed_)
        return;
    slot.timestamp = nal.timestamp;
    slot.capture_timestamp_us = nal.capture_timestamp_us;
    slot.keyframe = nal.keyframe;
    slot.readers = readers_.size();
    for (auto& reader : readers_)
        reader.pending += count;
    write_slot_ = (write_slot_ + 1) % slots_.size();
    lock.unlock();
    changed_.notify_all();
}

const RtpPacket& RtpPacketPool::output_get(std::size_t consumer, std::uint8_t playout_delay_id) {
    std::unique_lock<std::mutex> lock(mutex_);
    auto& reader = readers_[consumer];
    changed_.wait(lock, [&] {
        return closed_ || (reader.pending && !slots_[reader.slot].borrowed);
    });
    if (closed_)
        return end_packet_;
    auto& slot = slots_[reader.slot];
    slot.borrowed = true;
    lock.unlock();

    const auto& part = slot.parts[reader.part];
    const auto rtp_header_size = header_size + (playout_delay_id ? kPlayoutDelayExtensionSize : 0);
    const auto prefix = rtp_header_size + (part.fu_indicator ? 2 : 0);
    auto* start = slot.mapping + page_size_ + part.body_offset - prefix;
    sync_cpu(slot.fd, DMA_BUF_SYNC_START);
    std::memcpy(reader.saved.data(), start, prefix);

    auto& packet = reader.packet;
    packet.v = 2;
    packet.x = playout_delay_id != 0;
    packet.pt = kVideoPayloadType;
    packet.m = reader.part + 1 == slot.parts.size();
    packet.sn = htons(part.sequence);
    packet.timestamp = htonl(slot.timestamp);
    packet.ssrc = htonl(kVideoSsrc);
    start[0] = static_cast<std::uint8_t>(0x80 | (packet.x << 4));
    start[1] = static_cast<std::uint8_t>((packet.m << 7) | packet.pt);
    std::memcpy(start + 2, &packet.sn, sizeof(packet.sn));
    std::memcpy(start + 4, &packet.timestamp, sizeof(packet.timestamp));
    std::memcpy(start + 8, &packet.ssrc, sizeof(packet.ssrc));
    if (playout_delay_id) {
        // RFC 8285 单字节格式：1 个 32 位字，3 字节的 MIN / MAX 均为 0。
        const std::uint8_t extension[kPlayoutDelayExtensionSize] = {
            0xbe, 0xde, 0, 1, static_cast<std::uint8_t>((playout_delay_id << 4) | 2), 0, 0, 0
        };
        std::memcpy(start + header_size, extension, sizeof(extension));
    }
    auto* payload = start + rtp_header_size;
    if (part.fu_indicator) {
        payload[0] = part.fu_indicator;
        payload[1] = part.fu_header;
    }
    packet.data = reinterpret_cast<const std::byte*>(start);
    packet.payload = payload;
    packet.size = prefix + part.body_size;
    packet.capture_timestamp_us = slot.capture_timestamp_us;
    packet.keyframe = slot.keyframe;
    packet.frame_start = reader.part == 0;
    return packet;
}

void RtpPacketPool::output_put(std::size_t consumer) {
    auto& reader = readers_[consumer];
    auto& slot = slots_[reader.slot];
    const auto& part = slot.parts[reader.part];
    const auto prefix = reader.packet.size - part.body_size;
    auto* start = slot.mapping + page_size_ + part.body_offset - prefix;
    std::memcpy(start, reader.saved.data(), prefix);
    sync_cpu(slot.fd, DMA_BUF_SYNC_END);

    {
        const std::lock_guard<std::mutex> lock(mutex_);
        slot.borrowed = false;
        --reader.pending;
        if (++reader.part == slot.parts.size()) {
            reader.part = 0;
            reader.slot = (reader.slot + 1) % slots_.size();
            --slot.readers;
        }
    }
    changed_.notify_all();
}

void RtpPacketPool::close() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        closed_ = true;
    }
    changed_.notify_all();
}

}  // namespace lingmu
