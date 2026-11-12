#include "dds_detection_subscriber.h"
#include "dds_topics.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <future>
#include <iostream>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <unistd.h>

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using lingmu::DetectionBox;
using lingmu::DetectionResult;
using lingmu::controller::DDSDetectionSubscriber;

void expect(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

template<typename Predicate>
void wait_until(Predicate predicate, const char* message) {
    const auto deadline = Clock::now() + 5s;
    while (!predicate()) {
        expect(Clock::now() < deadline, message);
        std::this_thread::sleep_for(5ms);
    }
}

class RecordingListener final : public DDSDetectionSubscriber::Listener {
public:
    void on_detection(const DetectionResult& detection) override {
        std::unique_lock<std::mutex> lock(mutex_);
        latest_ = detection;
        ++received_;
        wake_.notify_all();
        // 故意阻塞一次，验证解绑会等待已进入的回调结束。
        if (block_)
            wake_.wait_for(lock, 5s, [this] { return released_; });
    }

    DetectionResult wait_for_frame(std::uint64_t frame_id) {
        std::unique_lock<std::mutex> lock(mutex_);
        expect(wake_.wait_for(lock, 5s, [this, frame_id] {
            return latest_ && latest_->frame_id() == frame_id;
        }), "DDS listener did not receive the expected frame");
        return *latest_;
    }

    void block_next_callback() {
        std::lock_guard<std::mutex> lock(mutex_);
        block_ = true;
        released_ = false;
    }

    void release_callback() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            released_ = true;
            block_ = false;
        }
        wake_.notify_all();
    }

    std::uint64_t received() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return received_;
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::optional<DetectionResult> latest_;
    std::uint64_t received_ = 0;
    bool block_ = false;
    bool released_ = false;
};

class ThrowingListener final : public DDSDetectionSubscriber::Listener {
public:
    void on_detection(const DetectionResult&) override {
        received.fetch_add(1);
        throw std::runtime_error("expected detection listener exception");
    }

    std::atomic<std::uint64_t> received{0};
};

DetectionResult make_detection(std::uint64_t frame_id) {
    DetectionBox box;
    box.left(100);
    box.top(80);
    box.right(220);
    box.bottom(300);
    box.score(0.875f);

    DetectionResult detection;
    detection.frame_id(frame_id);
    detection.capture_timestamp_us(123456);
    detection.image_width(640);
    detection.image_height(480);
    detection.target("person");
    detection.boxes({box});
    return detection;
}

void check_delivery_and_detach() {
    // Listener 比订阅对象先构造，退出时订阅对象先结束 DDS 回调。
    ThrowingListener throwing;
    RecordingListener listener;
    RecordingListener other;
    DDSDetectionSubscriber subscriber;
    // 第一个 Listener 抛异常，后续 Listener 仍须收到同一帧。
    subscriber.register_listener(throwing);
    subscriber.register_listener(listener);
    subscriber.register_listener(listener);
    subscriber.register_listener(other);

    dds::domain::DomainParticipant participant(lingmu::common::kDdsDomainId);
    dds::topic::Topic<DetectionResult> topic(
        participant, lingmu::common::kDetectionTopicName);
    dds::pub::Publisher publisher(participant);
    dds::pub::DataWriter<DetectionResult> writer(publisher, topic);
    wait_until([&] {
        return writer.publication_matched_status().current_count() == 1;
    }, "DDS writer did not match the detection subscriber");

    auto detection = make_detection(1);
    writer.write(detection);
    const auto first = listener.wait_for_frame(1);
    expect(other.wait_for_frame(1).frame_id() == 1 &&
               throwing.received.load() == 1 && listener.received() == 1,
           "DDS must notify every Listener once despite duplicate registration or exceptions");
    expect(first.capture_timestamp_us() == 123456 &&
               first.image_width() == 640 && first.image_height() == 480 &&
               first.target() == "person" && first.boxes().size() == 1 &&
               first.boxes()[0].left() == 100 &&
               first.boxes()[0].top() == 80 &&
               first.boxes()[0].right() == 220 &&
               first.boxes()[0].bottom() == 300 &&
               first.boxes()[0].score() == 0.875f,
           "DDS listener must preserve all detection fields in its copy");

    detection.frame_id(2);
    detection.boxes()[0].left(200);
    writer.write(detection);
    expect(listener.wait_for_frame(2).boxes()[0].left() == 200 &&
               first.frame_id() == 1 && first.boxes()[0].left() == 100,
           "new DDS samples must not modify an earlier copied detection");
    expect(other.wait_for_frame(2).boxes()[0].left() == 200 &&
               listener.received() == 2 && other.received() == 2,
           "registered DDS Listeners must both receive subsequent frames once");

    listener.block_next_callback();
    detection.frame_id(3);
    // 进程内 DDS 投递也可能同步发生在 writer.write 的调用线程。
    auto writing = std::async(std::launch::async, [&] { writer.write(detection); });
    listener.wait_for_frame(3);
    std::promise<void> clearing_started;
    auto started = clearing_started.get_future();
    auto cleared = std::async(std::launch::async, [&] {
        clearing_started.set_value();
        subscriber.unregister_listener(listener);
    });
    started.wait();
    const bool waited_for_callback =
        cleared.wait_for(50ms) == std::future_status::timeout;
    listener.release_callback();
    writing.get();
    cleared.get();
    expect(waited_for_callback,
           "unregister_listener must wait for its in-flight callback to finish");
    other.wait_for_frame(3);

    const auto received_before = listener.received();
    detection.frame_id(4);
    writer.write(detection);
    other.wait_for_frame(4);
    expect(listener.received() == received_before,
           "unregistering one DDS Listener must leave other Listeners active");

    subscriber.register_listener(listener);
    detection.frame_id(5);
    writer.write(detection);
    expect(listener.wait_for_frame(5).boxes()[0].left() == 200,
           "DDS delivery must resume after registering a Listener again");
    other.wait_for_frame(5);
    subscriber.clear_listeners();

    const auto listener_before_clear = listener.received();
    const auto other_before_clear = other.received();
    const auto throwing_before_clear = throwing.received.load();
    detection.frame_id(6);
    writer.write(detection);
    std::this_thread::sleep_for(100ms);
    expect(listener.received() == listener_before_clear &&
               other.received() == other_before_clear &&
               throwing.received.load() == throwing_before_clear,
           "clear_listeners must stop delivery to every registered DDS Listener");
}

}  // namespace

int main() {
    try {
        // 固定域和话题仍按生产接口使用；独立发现标签防止测试帧进入
        // 同机正在运行的 controller，也避免其他 DDS 参与者影响匹配计数。
        const auto configuration =
            "<CycloneDDS><Domain><Discovery><Tag>lingmu-dds-listener-test-" +
            std::to_string(::getpid()) +
            "</Tag></Discovery></Domain></CycloneDDS>";
        expect(::setenv("CYCLONEDDS_URI", configuration.c_str(), 1) == 0,
               "failed to isolate the DDS test discovery domain");
        check_delivery_and_detach();
        std::cout << "DDS detection Listener delivery and lifetime passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "DDS detection Listener test failed: "
                  << error.what() << '\n';
        return 1;
    }
}
