#pragma once

#include "DetectionResult.hpp"

#include <dds/dds.hpp>
#include <mutex>
#include <vector>

namespace lingmu::controller {

class DDSDetectionSubscriber final
    : private dds::sub::NoOpDataReaderListener<DetectionResult> {
public:
    class Listener {
    public:
        virtual ~Listener() = default;
        // 在 DDS 接收线程执行；只复制消息到缓冲区，须短时、非阻塞。
        virtual void on_detection(const DetectionResult& detection) = 0;
    };

    DDSDetectionSubscriber();
    ~DDSDetectionSubscriber() override;
    DDSDetectionSubscriber(const DDSDetectionSubscriber&) = delete;
    DDSDetectionSubscriber& operator=(const DDSDetectionSubscriber&) = delete;

    // 重复注册同一 Listener 不会重复通知；可在接收期间增加 Listener。
    // 回调须短时、非阻塞，不能在回调内注册、注销或清空 Listener。
    void register_listener(Listener& listener);
    // 解绑或清空会等待当前广播结束。
    // Listener 必须存活至 unregister_listener 或 clear_listeners 返回。
    void unregister_listener(Listener& listener);
    void clear_listeners();
    void log_info() const;

private:
    void on_data_available(dds::sub::DataReader<DetectionResult>& reader) override;

    // 先构造、后析构，覆盖 DDS reader 的完整回调生命周期。
    std::mutex reader_mutex_;
    std::mutex listener_mutex_;
    std::vector<Listener*> listeners_;
    // 按依赖顺序构造，析构时先释放 reader，最后释放 participant。
    dds::domain::DomainParticipant participant_;
    dds::topic::Topic<DetectionResult> topic_;
    dds::sub::Subscriber subscriber_;
    dds::sub::DataReader<DetectionResult> reader_;
};

}  // namespace lingmu::controller
