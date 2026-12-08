#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace lingmu {

/**
 * @brief CamFrameBuf
 * @details 存放单个原始帧数据的 dma-buf
 */
struct CamFrameBuf {
    int fd_;                    ///< DMA-BUF 文件描述符 必须有
    void* address = nullptr;    ///< 保留字段
    std::uint32_t length = 0;   ///< 保留字段
};

/**
 * @brief CamFrameMeta
 * @details 存放单个原始帧元数据
 */
struct CamFrameMeta {
    std::uint64_t monotonous_id = 0;
    std::int64_t capture_timestamp_us = 0;
    std::uint32_t image_width = 0;
    std::uint32_t image_height = 0;
    std::uint32_t stride = 0;
    std::size_t data_size = 0;
};

struct CamFrame {
    CamFrameBuf buf;
    CamFrameMeta meta;
};

/**
 * @brief CamFramePool
 * @details 管理一组 CamFrameBuf, 支持一个生产者和多个消费者
 */
class CamFramePool {
public:
    explicit CamFramePool(int consumer_cnt);
    ~CamFramePool();
    CamFramePool(const CamFramePool&) = delete;
    CamFramePool& operator=(const CamFramePool&) = delete;

    /**
     * @brief 设置缓冲区数量和每个缓冲区的长度
     * @details 生产者调用且只能调用一次
     * @param buf_cnt 
     * @param len 
     * @return std::vector<int> 缓冲区按顺序的 DMA-BUF 文件描述符，用于让摄像头驱动内的缓冲区和 CamFramePool 的缓冲区顺序一致
     */
    std::vector<int> set_pool(int buf_cnt, int len);
    /**
     * @brief 在构造时预留的消费者表中注册，从下一次发布开始读取
     * @details 消费者ID从 0 开始递增
     */
    int register_consumer();
    /**
     * @brief 获取水位
     * @details 读写指针之差
     * @return int
     */
    int water_level(int consumer_id) const;
    /**
     * @brief 获取注册的消费者数量
     *
     * @return int 
     */
    int cnt_consumers();
    /**
     * @brief 获取缓冲区数量
     * 
     * @return std::size_t 
     */
    std::size_t buf_cnt() const noexcept { return container_.size(); }

    /**
     * @brief put 从 Camera 取出的帧
     */
    void input_put(const CamFrame& camframe);
    /**
     * @brief 阻塞等待该消费者的下一帧，引用有效到对应的 output_put
     * @details 池关闭时返回 fd 为 -1 的结束帧，无须调用 output_put
     * @param max_behind_frames 待读帧数超过此值时直接读取最新帧，默认逐帧读取
     */
    const CamFrame& output_get(
        int consumer_id, std::uint32_t max_behind_frames = std::numeric_limits<std::uint32_t>::max());
    /**
     * @brief 完成读取后释放当前帧，每个消费者一次只能持有一帧
     */
    void output_put(int consumer_id);

    /**
     * @brief 获取需要回收的帧数量
     * @details 把所有读指针与回收指针比较，计算出可以回收的帧数量
     * @return int 
     */
    int cnt_need_to_recycle();
    /**
     * @brief 从待回收的帧中取出一个，返回其引用
     * @details 返回回收指针指向的帧的引用，回收指针前移
     * @return CamFrame& 
     */
    CamFrame& recycle_one();
    void close();

private:
    int fd_heap_ = -1;                              // DMA-BUF 文件描述符堆
    std::vector<CamFrame> container_;               // 缓冲区容器, 构造时初始化
    std::atomic<int> write_index_ = 0;              // 写指针
    std::atomic<int> recycle_index_ = 0;            // 回收指针
    std::vector<std::atomic<int>> read_indices_;    // 读指针数组, 构造时初始化

    bool closed() const;

    int next_index(int index) const noexcept;
    int cursor_distance(int end, int begin) const noexcept;
    void wake_consumers() noexcept;

    std::vector<int> buffer_fds_;
    int registered_consumer_count_ = 0;
    int cursor_modulus_ = 0;
    std::atomic<std::uint32_t> notification_ = 0;
    std::atomic<bool> closed_ = false;
    const CamFrame end_frame_{{-1}, {}};
};

}  // namespace lingmu
