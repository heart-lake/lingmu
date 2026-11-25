#include "inference.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fcntl.h>
#include <im2d.hpp>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <memory>
#include <pthread.h>
#include <rknn_api.h>
#include <spdlog/spdlog.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>

namespace lingmu {

namespace {

struct WorkerCore {
    rknn_core_mask mask;
    const char* name;
};

constexpr std::array kWorkerCores{
    WorkerCore{RKNN_NPU_CORE_0, "npu0"},
    WorkerCore{RKNN_NPU_CORE_1, "npu1"},
    WorkerCore{RKNN_NPU_CORE_2, "npu2"},
};

// 从模型输入坐标还原到原画面时，先减去补边，再除以缩放比例。
struct LetterboxTransform {
    float scale = 1.0F;
    int left = 0;
    int top = 0;
};

struct OutputTensor {
    std::vector<std::uint32_t> shape;
    std::vector<float> values;
};

struct InferenceResult {
    std::vector<OutputTensor> outputs;
};

class RknnModel {
public:
    RknnModel(std::string path, rknn_core_mask core, const CamFrameMeta& camera_layout)
        : path_(std::move(path)), camera_layout_(camera_layout) {
        rknn_init(&context_, path_.data(), 0, 0, nullptr);
        rknn_set_core_mask(context_, core);

        rknn_tensor_attr attribute{};
        rknn_query(context_, RKNN_QUERY_NATIVE_NHWC_INPUT_ATTR, &attribute, sizeof(attribute));
        const int width = static_cast<int>(attribute.dims[2]);
        const int height = static_cast<int>(attribute.dims[1]);
        const int stride = attribute.w_stride == 0 ? width : static_cast<int>(attribute.w_stride);
        input_size_ = attribute.size_with_stride;

        const int heap = ::open("/dev/dma_heap/system-uncached", O_RDWR | O_CLOEXEC);
        dma_heap_allocation_data allocation{};
        allocation.len = input_size_;
        allocation.fd_flags = O_RDWR | O_CLOEXEC;
        ::ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &allocation);
        ::close(heap);
        input_fd_ = static_cast<int>(allocation.fd);
        input_address_ = ::mmap(nullptr, input_size_, PROT_READ | PROT_WRITE, MAP_SHARED, input_fd_, 0);

        // 补边只初始化一次，RGA 逐帧覆盖中间的图像区域。
        constexpr int kLetterboxGray = 114;
        dma_buf_sync sync{DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE};
        ::ioctl(input_fd_, DMA_BUF_IOCTL_SYNC, &sync);
        std::memset(input_address_, kLetterboxGray, input_size_);
        sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE;
        ::ioctl(input_fd_, DMA_BUF_IOCTL_SYNC, &sync);

        const auto handle = importbuffer_fd(input_fd_, static_cast<int>(input_size_));
        destination_ = wrapbuffer_handle(handle, width, height, RK_FORMAT_RGB_888, stride, height);

        // INT8 模型接受 RGB888 DMA-BUF，归一化和量化由 NPU 执行。
        input_tensor_ = rknn_create_mem_from_fd(context_, input_fd_, input_address_, input_size_, 0);
        attribute.type = RKNN_TENSOR_UINT8;
        attribute.fmt = RKNN_TENSOR_NHWC;
        attribute.pass_through = 0;
        rknn_set_io_mem(context_, input_tensor_, &attribute);

        letterbox_.scale = std::min(static_cast<float>(width) / camera_layout.image_width,
                                    static_cast<float>(height) / camera_layout.image_height);
        const int content_width = static_cast<int>(camera_layout.image_width * letterbox_.scale);
        const int content_height = static_cast<int>(camera_layout.image_height * letterbox_.scale);
        letterbox_.left = (width - content_width) / 2;
        letterbox_.top = (height - content_height) / 2;
        content_ = {letterbox_.left, letterbox_.top, content_width, content_height};

        rknn_input_output_num counts{};
        rknn_query(context_, RKNN_QUERY_IN_OUT_NUM, &counts, sizeof(counts));
        prediction_.outputs.resize(counts.n_output);
        outputs_.resize(counts.n_output);
        for (std::uint32_t index = 0; index < counts.n_output; ++index) {
            rknn_tensor_attr output{};
            output.index = index;
            rknn_query(context_, RKNN_QUERY_OUTPUT_ATTR, &output, sizeof(output));

            auto& tensor = prediction_.outputs[index];
            tensor.shape.assign(output.dims, output.dims + output.n_dims);
            tensor.values.resize(output.n_elems);
            outputs_[index] = {1, 1, index, tensor.values.data(),
                               static_cast<std::uint32_t>(tensor.values.size() * sizeof(float))};
        }
    }

    ~RknnModel() {
        releasebuffer_handle(destination_.handle);
        rknn_destroy_mem(context_, input_tensor_);
        ::munmap(input_address_, input_size_);
        ::close(input_fd_);
        rknn_destroy(context_);
    }
    RknnModel(const RknnModel&) = delete;
    RknnModel& operator=(const RknnModel&) = delete;

    int width() const noexcept { return destination_.width; }
    int height() const noexcept { return destination_.height; }
    const LetterboxTransform& letterbox() const noexcept { return letterbox_; }

    void log_info() const {
        rknn_sdk_version version{};
        rknn_query(context_, RKNN_QUERY_SDK_VERSION, &version, sizeof(version));
        spdlog::info("RKNN model loaded: path={}, runtime={}, NPU driver={}, input={}x{}, outputs={}",
                     path_, version.api_version, version.drv_version, width(), height(),
                     outputs_.size());
    }

    void prepare_input(int dma_buf_fd, int len) {
        const auto handle = importbuffer_fd(dma_buf_fd, len);
        // YUYV 的 V4L2 行跨度以字节计，RGA 的行跨度以像素计。
        const auto source = wrapbuffer_handle(handle, camera_layout_.image_width,
                                              camera_layout_.image_height, RK_FORMAT_YUYV_422,
                                              camera_layout_.stride / 2, camera_layout_.image_height);
        improcess(source, destination_, {}, {}, content_, {}, IM_SYNC);
        releasebuffer_handle(handle);
    }

    const InferenceResult& infer() {
        const auto count = static_cast<std::uint32_t>(outputs_.size());
        rknn_run(context_, nullptr);
        rknn_outputs_get(context_, count, outputs_.data(), nullptr);
        rknn_outputs_release(context_, count, outputs_.data());
        return prediction_;
    }

private:
    std::string path_;
    const CamFrameMeta& camera_layout_;
    rknn_context context_{};
    std::uint32_t input_size_;
    int input_fd_;
    void* input_address_;
    rknn_tensor_mem* input_tensor_;
    rga_buffer_t destination_;
    im_rect content_;
    LetterboxTransform letterbox_;
    InferenceResult prediction_;
    std::vector<rknn_output> outputs_;
};

// 四条边为原始画面的整数边界，解码时四舍五入并限制到画面范围。
struct DetectionCandidate {
    std::int32_t left, top, right, bottom;
    float score;
};

struct DetectionCandidates {
    std::string target;
    std::vector<DetectionCandidate> boxes;

    void log_debug(std::uint64_t frame_id) const;
};

class YoloV8Postprocess {
public:
    YoloV8Postprocess(std::string target, float confidence_threshold, float nms_threshold);
    int target_class() const noexcept { return static_cast<int>(target_class_); }
    // 按模型尺寸解码，反向还原补边和缩放，再裁剪、四舍五入。
    // 返回有面积、尚未去重的整数候选框。
    DetectionCandidates decode(const InferenceResult& prediction,
                               int model_width, int model_height,
                               int image_width, int image_height,
                               const LetterboxTransform& letterbox) const;
    // 对 decode 返回的候选框按评分原地去重。
    void suppress(DetectionCandidates& candidates) const;

private:
    static float decode_distance(const OutputTensor& boxes, std::size_t position,
                                 std::size_t grid_size, std::size_t side);
    static float intersection_over_union(const DetectionCandidate& first,
                                         const DetectionCandidate& second);

    std::string target_;
    std::size_t target_class_;
    float confidence_threshold_;
    float nms_threshold_;
};

// 当前 YOLOv8 模型有三种网格；每种输出定位、分类、辅助评分三组数组。
constexpr std::size_t kGridCount = 3;
constexpr std::size_t kOutputsPerGrid = 3;
constexpr std::size_t kSideCount = 4;  // left、top、right、bottom。
constexpr std::size_t kDistanceBins = 16;  // 每条边用距离 0..15 的分数表示。

std::int32_t round_coordinate(float coordinate, int limit) {
    // 先限制到有效边界，再四舍五入；double 可精确表示 int 范围内的边界。
    const auto bounded = std::clamp(static_cast<double>(coordinate), 0.0,
                                    static_cast<double>(limit));
    return static_cast<std::int32_t>(std::lround(bounded));
}

// 类别顺序来自 RKNN Model Zoo v2.3.0 的 yolov8/model/coco_80_labels_list.txt。
constexpr std::array<const char*, 80> kClassNames = {
    "person", "bicycle", "car", "motorcycle", "airplane", "bus", "train", "truck",
    "boat", "traffic light", "fire hydrant", "stop sign", "parking meter", "bench",
    "bird", "cat", "dog", "horse", "sheep", "cow", "elephant", "bear", "zebra",
    "giraffe", "backpack", "umbrella", "handbag", "tie", "suitcase", "frisbee", "skis",
    "snowboard", "sports ball", "kite", "baseball bat", "baseball glove", "skateboard",
    "surfboard", "tennis racket", "bottle", "wine glass", "cup", "fork", "knife",
    "spoon", "bowl", "banana", "apple", "sandwich", "orange", "broccoli", "carrot",
    "hot dog", "pizza", "donut", "cake", "chair", "couch", "potted plant", "bed",
    "dining table", "toilet", "tv", "laptop", "mouse", "remote", "keyboard",
    "cell phone", "microwave", "oven", "toaster", "sink", "refrigerator", "book",
    "clock", "vase", "scissors", "teddy bear", "hair drier", "toothbrush"
};


YoloV8Postprocess::YoloV8Postprocess(std::string target, float confidence_threshold,
                                   float nms_threshold)
    : target_(std::move(target)), confidence_threshold_(confidence_threshold),
      nms_threshold_(nms_threshold) {
    const auto found = std::find(kClassNames.begin(), kClassNames.end(), target_);
    target_class_ = static_cast<std::size_t>(found - kClassNames.begin());
}

float YoloV8Postprocess::decode_distance(const OutputTensor& boxes, std::size_t position,
                                        std::size_t grid_size, std::size_t side) {
    const auto first_channel = side * kDistanceBins;
    float maximum = boxes.values[first_channel * grid_size + position];
    for (std::size_t bin = 1; bin < kDistanceBins; ++bin)
        maximum = std::max(maximum, boxes.values[(first_channel + bin) * grid_size + position]);

    float weight_sum = 0.0F;
    float distance_sum = 0.0F;
    for (std::size_t bin = 0; bin < kDistanceBins; ++bin) {
        // Softmax：指数转为正权重；先减最大值可避免溢出，不改变权重比例。
        const float weight = std::exp(boxes.values[(first_channel + bin) * grid_size + position] -
                                      maximum);
        weight_sum += weight;
        distance_sum += static_cast<float>(bin) * weight;
    }
    return distance_sum / weight_sum;
}

DetectionCandidates YoloV8Postprocess::decode(const InferenceResult& prediction,
                                              int model_width, int model_height,
                                              int image_width, int image_height,
                                              const LetterboxTransform& letterbox) const {
    DetectionCandidates candidates{target_, {}};
    for (std::size_t grid = 0; grid < kGridCount; ++grid) {
        const auto& boxes = prediction.outputs[grid * kOutputsPerGrid];
        const auto& scores = prediction.outputs[grid * kOutputsPerGrid + 1];

        const auto grid_height = boxes.shape[2];
        const auto grid_width = boxes.shape[3];
        const auto grid_size = std::size_t(grid_height) * grid_width;

        // 输出网格对应模型输入，不能用去除补边后的原画面尺寸计算步长。
        const float stride_x = static_cast<float>(model_width) / grid_width;
        const float stride_y = static_cast<float>(model_height) / grid_height;
        for (std::size_t position = 0; position < grid_size; ++position) {
            // NCHW：同一类别的所有网格位置连续存放，相邻类别间隔 H*W 个数。
            std::size_t best_class = 0;
            float score = scores.values[position];
            for (std::size_t category = 1; category < kClassNames.size(); ++category) {
                const float value = scores.values[category * grid_size + position];
                if (value > score) {
                    score = value;
                    best_class = category;
                }
                // 已比较过目标类别且目标落败，后续比较无法改变筛选结果。
                if (category >= target_class_ && best_class != target_class_)
                    break;
            }
            if (best_class != target_class_ || score <= confidence_threshold_)
                continue;

            std::array<float, kSideCount> distances{};
            for (std::size_t side = 0; side < kSideCount; ++side)
                distances[side] = decode_distance(boxes, position, grid_size, side);
            // 参考点在网格中心；0.5 表示向右、向下各移动半个网格。
            const float reference_x = (static_cast<float>(position % grid_width) + 0.5F) * stride_x;
            const float reference_y = (static_cast<float>(position / grid_width) + 0.5F) * stride_y;
            // 先还原到原画面；例如 640×480→640×640 时，纵坐标减去顶部的 80。
            const float left = (reference_x - distances[0] * stride_x - letterbox.left) /
                               letterbox.scale;
            const float top = (reference_y - distances[1] * stride_y - letterbox.top) /
                              letterbox.scale;
            const float right = (reference_x + distances[2] * stride_x - letterbox.left) /
                                letterbox.scale;
            const float bottom = (reference_y + distances[3] * stride_y - letterbox.top) /
                                 letterbox.scale;
            // 分类数组已经过 Sigmoid，score 直接使用，不再变换或乘辅助评分。
            DetectionCandidate box{round_coordinate(left, image_width),
                                   round_coordinate(top, image_height),
                                   round_coordinate(right, image_width),
                                   round_coordinate(bottom, image_height), score};
            // 裁剪、取整后没有面积的框不进入后续 NMS。
            if (box.right > box.left && box.bottom > box.top)
                candidates.boxes.push_back(box);
        }
    }
    return candidates;
}

float YoloV8Postprocess::intersection_over_union(const DetectionCandidate& first,
                                                const DetectionCandidate& second) {
    const auto overlap_width = std::max(0, std::min(first.right, second.right) -
                                         std::max(first.left, second.left));
    const auto overlap_height = std::max(0, std::min(first.bottom, second.bottom) -
                                          std::max(first.top, second.top));
    // 右/下边界不包含在框内，面积不加 1；乘法前转浮点，避免整型溢出。
    const float overlap_area = static_cast<float>(overlap_width) * overlap_height;
    const float first_area = static_cast<float>(first.right - first.left) *
                             (first.bottom - first.top);
    const float second_area = static_cast<float>(second.right - second.left) *
                              (second.bottom - second.top);
    return overlap_area / (first_area + second_area - overlap_area);
}

void YoloV8Postprocess::suppress(DetectionCandidates& candidates) const {
    // 高分优先；stable_sort 在同分时保留候选框原有的顺序。
    std::stable_sort(candidates.boxes.begin(), candidates.boxes.end(),
                     [](const DetectionCandidate& first, const DetectionCandidate& second) {
                         return first.score > second.score;
                     });
    std::vector<DetectionCandidate> kept;
    kept.reserve(candidates.boxes.size());
    for (const auto& candidate : candidates.boxes) {
        bool duplicate = false;
        for (const auto& box : kept) {
            if (intersection_over_union(candidate, box) > nms_threshold_) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate)
            kept.push_back(candidate);
    }

    candidates.boxes = std::move(kept);
}

void DetectionCandidates::log_debug(std::uint64_t frame_id) const {
    if (!spdlog::should_log(spdlog::level::debug))
        return;
    spdlog::debug("Detections: frame_id={}, target={}, count={}",
                  frame_id, target, boxes.size());
    for (std::size_t index = 0; index < boxes.size(); ++index) {
        const auto& box = boxes[index];
        spdlog::debug("Detection: frame_id={}, index={}, score={}, box=[{},{},{},{}]",
                      frame_id, index, box.score,
                      box.left, box.top, box.right, box.bottom);
    }
}

}  // namespace

InferThreadPool::InferThreadPool(const CamFrameMeta& layout, std::vector<DetectorSettings> models)
    : layout_(layout), models_(std::move(models)) {
    workers_.reserve(kWorkerCores.size());
    for (std::size_t index = 0; index < kWorkerCores.size(); ++index)
        workers_.emplace_back(&InferThreadPool::work, this, index);
}

InferThreadPool::~InferThreadPool() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        closed_ = true;
    }
    cv_.notify_all();
    for (auto& worker : workers_)
        worker.join();
}

void InferThreadPool::input(InferTask task) {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        i_que_.push_back(task);
    }
    cv_.notify_one();
}

InferRes InferThreadPool::output(std::uint64_t cam_frame_idx) {
    std::unique_lock<std::mutex> lock(mutex_);
    output_ready_.wait(lock, [this, cam_frame_idx] {
        return o_que_.find(cam_frame_idx) != o_que_.end();
    });
    auto result = o_que_.extract(cam_frame_idx);
    return std::move(result.mapped());
}

void InferThreadPool::work(std::size_t worker_index) {
    const auto& core = kWorkerCores[worker_index];
    pthread_setname_np(pthread_self(), core.name);
    std::vector<std::unique_ptr<RknnModel>> models;
    models.reserve(models_.size());
    for (const auto& config : models_) {
        auto model = std::make_unique<RknnModel>(config.model, core.mask, layout_);
        if (worker_index == 0)
            model->log_info();
        models.push_back(std::move(model));
    }

    for (;;) {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [this] { return closed_ || !i_que_.empty(); });
        if (i_que_.empty())
            return;

        const auto task = i_que_.front();
        i_que_.pop_front();
        lock.unlock();

        auto& model = *models[task.model_idx];
        model.prepare_input(task.dma_buf_fd, task.len);

        const auto& config = models_[task.model_idx];
        const YoloV8Postprocess postprocess(config.target, task.conf_thresh, config.nms_threshold);
        auto detections = postprocess.decode(model.infer(), model.width(), model.height(),
                                            layout_.image_width, layout_.image_height,
                                            model.letterbox());
        postprocess.suppress(detections);
        detections.log_debug(task.cam_frame_idx);

        InferRes result{task.cam_frame_idx, {}, task.capture_timestamp_us};
        result.res.reserve(detections.boxes.size());
        for (const auto& box : detections.boxes) {
            const Rect rect{box.left, box.top, box.right - 1, box.bottom - 1};
            result.res.emplace_back(postprocess.target_class(), rect, box.score);
        }

        lock.lock();
        o_que_.emplace(task.cam_frame_idx, std::move(result));
        lock.unlock();
        output_ready_.notify_all();
    }
}

}  // namespace lingmu
