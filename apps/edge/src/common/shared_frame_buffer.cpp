#include "shared_frame_buffer.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <linux/videodev2.h>
#include <new>
#include <pthread.h>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <sys/mman.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>

namespace lingmu::common {

// 共享区域只保存固定字段；不存放含进程内指针的 FrameDescriptor/string/vector。
struct SharedFrameBuffer::Header {
    std::uint32_t slot_count;
    std::uint32_t width;
    std::uint32_t height;
};

struct SharedFrameBuffer::Slot {
    pthread_mutex_t mutex;
    std::uint64_t frame_id;  // 0 表示尚未写入完整帧。
    std::int64_t capture_timestamp_us;
    // 像素紧跟在 Slot 后面，容量在整个共享对象的生命周期内保持不变。
};

// 一次调用内持有槽位，离开作用域时解锁，包括提前返回和异常退出。
class SharedFrameBuffer::SlotLock {
public:
    explicit SlotLock(Slot& slot) {
        const int error = ::pthread_mutex_trylock(&slot.mutex);
        if (error == EBUSY) return;
        // pthread 接口直接返回错误编号，不通过 errno 返回。
        if (error != 0)
            throw std::system_error(error, std::generic_category(), "pthread_mutex_trylock");
        slot_ = &slot;
    }
    ~SlotLock() { if (slot_) ::pthread_mutex_unlock(&slot_->mutex); }
    SlotLock(const SlotLock&) = delete;
    SlotLock& operator=(const SlotLock&) = delete;
    explicit operator bool() const noexcept { return slot_ != nullptr; }

private:
    Slot* slot_ = nullptr;
};

SharedFrameBuffer SharedFrameBuffer::create(const std::string& name,
    std::uint32_t slot_count, std::uint32_t width, std::uint32_t height) {
    // C++17 直接构造返回对象，不复制映射及其清理责任。
    return SharedFrameBuffer(name, true, slot_count, width, height);
}

SharedFrameBuffer SharedFrameBuffer::open(const std::string& name) {
    return SharedFrameBuffer(name, false, 0, 0, 0);
}

std::size_t SharedFrameBuffer::configure_layout(const Header& info) {
    const auto row_bytes = std::uint64_t(info.width) * 2;  // YUYV 每像素 2 字节。
    if (info.slot_count == 0 || info.width == 0 || info.height == 0 || info.width % 2 != 0 ||
        row_bytes > std::numeric_limits<std::uint32_t>::max())
        throw std::invalid_argument("shared buffer requires slots and an even-width YUYV image");
    const auto frame_bytes = row_bytes * info.height;
    if (frame_bytes > std::numeric_limits<std::uint32_t>::max())
        throw std::invalid_argument("shared frame exceeds the descriptor byte range");
    stride_ = static_cast<std::uint32_t>(row_bytes);
    frame_size_ = static_cast<std::uint32_t>(frame_bytes);

    // 每个 Slot 含互斥锁和 64 位字段，起始地址必须满足该结构体的对齐要求。
    // 这里只对齐槽位起点，不改变图像 stride，也不增加行末填充。
    const auto alignment = alignof(Slot);
    slots_offset_ = (sizeof(Header) + alignment - 1) / alignment * alignment;
    slot_size_ = (sizeof(Slot) + std::size_t(frame_size_) + alignment - 1) / alignment * alignment;
    const auto limit = static_cast<std::size_t>(std::numeric_limits<off_t>::max());
    if (slot_size_ > limit || info.slot_count > (limit - slots_offset_) / slot_size_)
        throw std::invalid_argument("shared buffer exceeds the mapping size range");
    return slots_offset_ + info.slot_count * slot_size_;
}

SharedFrameBuffer::SharedFrameBuffer(const std::string& name, bool create,
    std::uint32_t slot_count, std::uint32_t width, std::uint32_t height)
    : name_(name), mapping_(MAP_FAILED) {
    if (name_.size() < 2 || name_[0] != '/' || name_.find('/', 1) != std::string::npos ||
        name_.find('\0') != std::string::npos)
        throw std::invalid_argument("shared memory name must have the form /name");
    try {
        Header info{slot_count, width, height};
        if (create) mapping_size_ = configure_layout(info);
        const int flags = create ? O_CREAT | O_EXCL | O_RDWR : O_RDWR;
        fd_ = ::shm_open(name_.c_str(), flags, S_IRUSR | S_IWUSR);
        if (fd_ < 0)
            throw std::system_error(errno, std::generic_category(), "shm_open");
        owner_ = create;  // 只清理本实例成功创建的对象，不接管已有对象。
        if (create) {
            if (::ftruncate(fd_, static_cast<off_t>(mapping_size_)) < 0)
                throw std::system_error(errno, std::generic_category(), "ftruncate shared buffer");
        } else {
            struct stat information{};
            if (::fstat(fd_, &information) < 0)
                throw std::system_error(errno, std::generic_category(), "fstat shared buffer");
            if (information.st_size < static_cast<off_t>(sizeof(Header)))
                throw std::runtime_error("shared buffer has no complete header");
            mapping_size_ = static_cast<std::size_t>(information.st_size);
        }
        mapping_ = ::mmap(nullptr, mapping_size_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
        if (mapping_ == MAP_FAILED)
            throw std::system_error(errno, std::generic_category(), "mmap shared buffer");
        if (!create) {
            if (configure_layout(header()) != mapping_size_)
                throw std::runtime_error("shared buffer size does not match its layout");
            return;
        }

        new (mapping_) Header(info);
        pthread_mutexattr_t attributes;
        int error = ::pthread_mutexattr_init(&attributes);
        if (error != 0)
            throw std::system_error(error, std::generic_category(), "pthread_mutexattr_init");
        std::uint32_t initialized = 0;
        try {
            error = ::pthread_mutexattr_setpshared(&attributes, PTHREAD_PROCESS_SHARED);
            if (error != 0)
                throw std::system_error(error, std::generic_category(), "pthread_mutexattr_setpshared");
            for (; initialized < slot_count; ++initialized) {
                auto& current_slot = slot(initialized);
                new (&current_slot) Slot{};
                error = ::pthread_mutex_init(&current_slot.mutex, &attributes);
                if (error != 0)
                    throw std::system_error(error, std::generic_category(), "pthread_mutex_init");
            }
        } catch (...) {
            for (std::uint32_t index = 0; index < initialized; ++index)
                ::pthread_mutex_destroy(&slot(index).mutex);
            ::pthread_mutexattr_destroy(&attributes);
            throw;
        }
        ::pthread_mutexattr_destroy(&attributes);
    } catch (...) {
        release();
        throw;
    }
}

SharedFrameBuffer::~SharedFrameBuffer() { release(); }

void SharedFrameBuffer::release() noexcept {
    // 不销毁可能仍被另一进程使用的锁；最后一个映射释放后，Linux 回收底层存储。
    if (mapping_ != MAP_FAILED) ::munmap(mapping_, mapping_size_);
    if (fd_ >= 0) ::close(fd_);
    if (owner_) ::shm_unlink(name_.c_str());
    mapping_ = MAP_FAILED;
    fd_ = -1;
    owner_ = false;
}

SharedFrameBuffer::Header& SharedFrameBuffer::header() const noexcept {
    return *static_cast<Header*>(mapping_);
}

SharedFrameBuffer::Slot& SharedFrameBuffer::slot(std::uint32_t index) const noexcept {
    auto* bytes = static_cast<std::uint8_t*>(mapping_);
    return *reinterpret_cast<Slot*>(bytes + slots_offset_ + index * slot_size_);
}

std::uint8_t* SharedFrameBuffer::slot_pixels(Slot& current_slot) const noexcept {
    return reinterpret_cast<std::uint8_t*>(&current_slot) + sizeof(Slot);
}

std::optional<FrameDescriptor> SharedFrameBuffer::try_write(std::uint64_t frame_id,
    std::int64_t capture_timestamp_us, const std::uint8_t* pixels, std::size_t size) {
    if (!owner_) throw std::logic_error("only the shared buffer creator may write frames");
    if (frame_id == 0 || frame_id <= last_written_id_ || capture_timestamp_us < 0 ||
        !pixels || size != frame_size_)
        throw std::invalid_argument("invalid shared YUYV frame or non-increasing frame id");
    const auto& info = header();
    for (std::uint32_t attempt = 0; attempt < info.slot_count; ++attempt) {
        const auto index = next_slot_;
        next_slot_ = index + 1 == info.slot_count ? 0 : index + 1;
        auto& current_slot = slot(index);
        SlotLock lock(current_slot);
        if (!lock) continue;
        // 在锁内保存本次描述，返回后即使槽位被复用，描述仍保留本帧的信息。
        FrameDescriptor descriptor(frame_id, capture_timestamp_us, name_, index,
            info.width, info.height, V4L2_PIX_FMT_YUYV, stride_, frame_size_);
        std::memcpy(slot_pixels(current_slot), pixels, size);
        current_slot.frame_id = frame_id;
        current_slot.capture_timestamp_us = capture_timestamp_us;
        last_written_id_ = frame_id;
        return descriptor;
    }
    spdlog::warn("drop: reason=no_writable_slot frame_id={}", frame_id);
    return std::nullopt;
}

bool SharedFrameBuffer::try_read(const FrameDescriptor& descriptor,
                                std::vector<std::uint8_t>& pixels) {
    const auto& info = header();
    if (descriptor.shared_memory_name() != name_ || descriptor.slot_index() >= info.slot_count) {
        spdlog::warn("drop: reason=descriptor_mismatch frame_id={} slot={}",
                     descriptor.frame_id(), descriptor.slot_index());
        return false;
    }
    auto& current_slot = slot(descriptor.slot_index());
    const char* drop_reason = nullptr;
    {
        SlotLock lock(current_slot);
        if (!lock) {
            drop_reason = "slot_busy";
        } else if (descriptor.frame_id() == 0 || descriptor.frame_id() <= last_read_id_ ||
                   current_slot.frame_id != descriptor.frame_id()) {
            drop_reason = "stale_descriptor";
        } else if (descriptor.capture_timestamp_us() != current_slot.capture_timestamp_us ||
                   descriptor.image_width() != info.width ||
                   descriptor.image_height() != info.height ||
                   descriptor.pixel_format() != V4L2_PIX_FMT_YUYV ||
                   descriptor.stride() != stride_ || descriptor.data_size() != frame_size_) {
            drop_reason = "descriptor_mismatch";
        } else {
            pixels.resize(frame_size_);
            std::memcpy(pixels.data(), slot_pixels(current_slot), frame_size_);
            last_read_id_ = descriptor.frame_id();
            return true;
        }
    }
    // 失败原因在锁内确定，释放槽位后再记录，避免等待日志队列时占锁。
    spdlog::warn("drop: reason={} frame_id={} slot={}",
                 drop_reason, descriptor.frame_id(), descriptor.slot_index());
    return false;
}

}  // namespace lingmu::common
