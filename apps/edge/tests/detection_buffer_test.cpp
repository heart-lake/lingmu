#include "detection_buffer.h"

#include <cassert>
#include <chrono>
#include <future>
#include <iostream>

using namespace lingmu;
using namespace std::chrono_literals;

int main() {
    DetectionBuffer buffer;
    for (std::uint64_t id = 1; id <= 40; ++id) {
        DetectionResult result;
        result.frame_id = id;
        result.boxes.push_back({1, 2, 3, 4, 0.9F});
        assert(buffer.publish(std::move(result)));
    }
    assert(buffer.size() == 16);
    for (std::uint64_t id = 25; id <= 40; ++id) {
        auto result = buffer.take();
        assert(result && result->frame_id == id && result->boxes.size() == 1);
    }
    assert(!buffer.take());
    auto reader = std::async(std::launch::async, [&] { return buffer.wait(); });
    buffer.close();
    assert(reader.wait_for(1s) == std::future_status::ready && !reader.get());
    assert(!buffer.publish({}));
    std::cout << "Detection FIFO, oldest eviction and close verified\n";
}
