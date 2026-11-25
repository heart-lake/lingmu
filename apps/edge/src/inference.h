#pragma once

#include "CamFrame.h"
#include "config.h"
#include "utils.h"

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <tuple>
#include <vector>

namespace lingmu {

struct InferTask{
    // image
    std::uint64_t cam_frame_idx;
    int dma_buf_fd;
    int len;
    std::int64_t capture_timestamp_us = 0;

    // 推理参数
    int model_idx;
    float conf_thresh;
};

struct InferRes{
    std::uint64_t cam_frame_idx;
    std::vector<std::tuple<int, Rect, float>> res;// 目标 id, 位置, 置信度
    std::int64_t capture_timestamp_us = 0;
};

/**
 * @brief 推理线程池
 * @details input 将数据放入输入队列，并通过条件变量唤醒工作线程。
 * 工作线程处理后将结果放入输出缓冲，output 等待并取出指定帧的结果。
 */
class InferThreadPool {
public:
    InferThreadPool(const CamFrameMeta& layout, std::vector<DetectorSettings> models);
    ~InferThreadPool();
    InferThreadPool(const InferThreadPool&) = delete;
    InferThreadPool& operator=(const InferThreadPool&) = delete;

    /**
     * @brief 输入推理任务
     * @param task 帧号唯一，原始 DMA-BUF 保留至 output 返回
     */
    void input(InferTask task);
    /**
     * @brief 输出推理结果
     * @param cam_frame_idx 要输出的结果对应的 cam_frame_idx，如果输出缓冲中没有对应的结果，则阻塞等待
     * @return InferRes
     */
    InferRes output(std::uint64_t cam_frame_idx);

private:
    void work(std::size_t worker_index);

    const CamFrameMeta layout_;
    const std::vector<DetectorSettings> models_;
    std::vector<std::thread> workers_;       // 工作线程
    std::condition_variable cv_;            // 条件变量，用于唤醒工作线程
    std::mutex mutex_;                      // 输入队列与输出缓冲共用的互斥锁
    std::deque<InferTask> i_que_;             // 输入队列
    std::map<std::uint64_t, InferRes> o_que_;  // 按 cam_frame_idx 保存结果
    std::condition_variable output_ready_;
    bool closed_ = false;
};

}  // namespace lingmu
