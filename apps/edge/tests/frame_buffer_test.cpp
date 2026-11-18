#include "frame_buffer.h"
#include "runtime.h"

#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

using namespace lingmu;
using namespace std::chrono_literals;

namespace lingmu {

using TestPixels = std::array<std::uint8_t, 64>;

TestPixels frame_pixels(std::uint64_t id) {
    TestPixels pixels{};
    for (std::size_t i = 0; i < pixels.size(); ++i)
        pixels[i] = static_cast<std::uint8_t>((id >> ((i % 8) * 8)) ^ (i * 29 + 7));
    return pixels;
}

bool stage_frame(FrameBuffer& frames, std::uint64_t id) {
    const auto pixels = frame_pixels(id);
    return frames.write(id, static_cast<std::int64_t>(id * 100 + 7),
                        pixels.data(), pixels.size());
}

bool publish_frame(FrameBuffer& frames, std::uint64_t id) {
    return stage_frame(frames, id) && frames.increment_write();
}

bool advance_reader(FrameBuffer& frames, FrameConsumer consumer) {
    return consumer == FrameConsumer::Encoder ? frames.increment_encoder_read()
                                               : frames.increment_detector_read();
}

bool rewind_reader(FrameBuffer& frames, FrameConsumer consumer) {
    return consumer == FrameConsumer::Encoder ? frames.decrement_encoder_read()
                                               : frames.decrement_detector_read();
}

void check_frame(const Frame& frame, std::uint64_t id) {
    const auto& metadata = frame.metadata;
    assert(metadata.frame_id == id);
    assert(metadata.capture_timestamp_us == static_cast<std::int64_t>(id * 100 + 7));
    assert(metadata.image_width == 8 && metadata.image_height == 4);
    assert(metadata.stride == 16 && metadata.data_size == TestPixels{}.size());
    const auto expected = frame_pixels(id);
    assert(frame.data != nullptr);
    for (std::size_t i = 0; i < expected.size(); ++i)
        assert(frame.data[i] == expected[i]);
}

template <typename T>
T finish_before_deadline(std::future<T>& result) {
    assert(result.wait_for(2s) == std::future_status::ready);
    return result.get();
}

template <typename Action>
void expect_logic_error(Action action) {
    bool rejected = false;
    try { action(); }
    catch (const std::logic_error&) { rejected = true; }
    assert(rejected);
}

void full_buffer_rejects_new_frames() {
    FrameBuffer frames(8, 4);
    const FrameBuffer& view = frames;
    assert(view.size() == 0);
    for (std::uint64_t id = 1; id <= FrameBuffer::capacity; ++id) {
        assert(publish_frame(frames, id));
        assert(view.size() == id);
    }
    // Unclaimed old frames also occupy slots: full must reject, never overwrite.
    auto rejected = std::async(std::launch::async, [&] {
        return publish_frame(frames, FrameBuffer::capacity + 1);
    });
    assert(!finish_before_deadline(rejected));
    assert(view.size() == FrameBuffer::capacity);
    for (std::uint64_t id = 1; id <= FrameBuffer::capacity; ++id) {
        auto encoded = frames.read(FrameConsumer::Encoder);
        auto inferred = frames.read(FrameConsumer::Detector);
        assert(encoded && inferred);
        check_frame(*encoded, id);
        check_frame(*inferred, id);
        assert(encoded->data == inferred->data);
        assert(view.size() == FrameBuffer::capacity + 1 - id);
        assert(frames.increment_encoder_read());
        assert(view.size() == FrameBuffer::capacity + 1 - id);
        assert(frames.increment_detector_read());
        assert(view.size() == FrameBuffer::capacity - id);
    }
    assert(view.size() == 0);
}

void both_readers_must_finish_before_reuse() {
    FrameBuffer frames(8, 4);
    assert(publish_frame(frames, 1));
    auto encoded = frames.read(FrameConsumer::Encoder);
    auto inferred = frames.read(FrameConsumer::Detector);
    assert(encoded && inferred);
    const auto* first_slot = encoded->data;
    for (std::uint64_t id = 2; id <= FrameBuffer::capacity; ++id)
        assert(publish_frame(frames, id));
    auto rejected = std::async(std::launch::async, [&] {
        return publish_frame(frames, FrameBuffer::capacity + 1);
    });
    assert(!finish_before_deadline(rejected));
    check_frame(*encoded, 1);
    check_frame(*inferred, 1);

    // Finishing one reader does not allow a writer to overwrite the other reader.
    assert(frames.increment_encoder_read());
    assert(frames.size() == FrameBuffer::capacity);
    assert(!publish_frame(frames, FrameBuffer::capacity + 2));
    check_frame(*inferred, 1);
    assert(frames.increment_detector_read());
    assert(frames.size() == FrameBuffer::capacity - 1);
    const auto replacement_id = FrameBuffer::capacity + 3;
    assert(publish_frame(frames, replacement_id));
    assert(frames.size() == FrameBuffer::capacity);

    for (std::uint64_t offset = 0; offset < FrameBuffer::capacity; ++offset) {
        const auto id = offset + 2 <= FrameBuffer::capacity ? offset + 2 : replacement_id;
        encoded = frames.read(FrameConsumer::Encoder);
        inferred = frames.read(FrameConsumer::Detector);
        assert(encoded && inferred);
        check_frame(*encoded, id);
        check_frame(*inferred, id);
        if (id == replacement_id)
            assert(encoded->data == first_slot && inferred->data == first_slot);
        assert(frames.increment_encoder_read());
        assert(frames.increment_detector_read());
    }
    assert(frames.size() == 0);
}

void explicit_completion_guards_reader_progress() {
    FrameBuffer frames(8, 4);
    expect_logic_error([&] { frames.increment_write(); });
    expect_logic_error([&] { frames.increment_encoder_read(); });
    expect_logic_error([&] { frames.increment_detector_read(); });
    const auto invalid = static_cast<FrameConsumer>(2);
    expect_logic_error([&] { frames.read(invalid); });
    assert(publish_frame(frames, 1));
    assert(publish_frame(frames, 2));
    expect_logic_error([&] { frames.increment_write(); });
    const auto* encoded = frames.read(FrameConsumer::Encoder);
    assert(encoded);
    check_frame(*encoded, 1);
    expect_logic_error([&] { frames.read(FrameConsumer::Encoder); });
    expect_logic_error([&] { frames.increment_detector_read(); });
    check_frame(*encoded, 1);
    assert(frames.size() == 2);
    assert(frames.increment_encoder_read());
    expect_logic_error([&] { frames.increment_encoder_read(); });
    // A rejected duplicate completion must not skip the second frame.
    encoded = frames.read(FrameConsumer::Encoder);
    assert(encoded);
    check_frame(*encoded, 2);
    for (std::uint64_t id = 1; id <= 2; ++id) {
        const auto* inferred = frames.read(FrameConsumer::Detector);
        assert(inferred);
        check_frame(*inferred, id);
        expect_logic_error([&] { frames.read(FrameConsumer::Detector); });
        assert(frames.increment_detector_read());
        expect_logic_error([&] { frames.increment_detector_read(); });
    }
    assert(frames.size() == 1);
    check_frame(*encoded, 2);
    assert(frames.increment_encoder_read());
    assert(frames.size() == 0);
}

void readers_have_independent_fifo_progress() {
    FrameBuffer frames(8, 4);
    for (std::uint64_t id = 1; id <= 8; ++id)
        assert(publish_frame(frames, id));
    for (std::uint64_t id = 1; id <= 8; ++id) {
        auto encoded = frames.read(FrameConsumer::Encoder);
        assert(encoded);
        check_frame(*encoded, id);
        assert(frames.increment_encoder_read());
    }
    assert(frames.size() == 8);
    auto waiting_encoder = std::async(std::launch::async, [&] {
        auto encoded = frames.read(FrameConsumer::Encoder);
        assert(encoded);
        check_frame(*encoded, 9);
        const auto id = encoded->metadata.frame_id;
        assert(frames.increment_encoder_read());
        return id;
    });
    assert(waiting_encoder.wait_for(30ms) == std::future_status::timeout);
    assert(publish_frame(frames, 9));
    assert(finish_before_deadline(waiting_encoder) == 9);
    for (std::uint64_t id = 1; id <= 9; ++id) {
        auto inferred = frames.read(FrameConsumer::Detector);
        assert(inferred);
        check_frame(*inferred, id);
        assert(frames.size() == 10 - id);
        assert(frames.increment_detector_read());
    }
    assert(frames.size() == 0);
}

void readers_skip_half_of_their_published_backlog_above_threshold() {
    FrameBuffer frames(8, 4);
    for (std::uint64_t id = 1; id <= 20; ++id)
        assert(publish_frame(frames, id));
    assert(stage_frame(frames, 21));

    const auto* encoded = frames.read(FrameConsumer::Encoder, 15);
    assert(encoded);
    check_frame(*encoded, 11);
    assert(frames.increment_encoder_read());
    const auto* inferred = frames.read(FrameConsumer::Detector, 20);
    assert(inferred);
    check_frame(*inferred, 1);
    assert(frames.increment_detector_read());

    assert(frames.increment_write());
    assert(publish_frame(frames, 22));
    inferred = frames.read(FrameConsumer::Detector, 5);
    assert(inferred);
    check_frame(*inferred, 12); // 21 published frames behind, skip 10.
    assert(frames.increment_detector_read());

    encoded = frames.read(FrameConsumer::Encoder, 15);
    assert(encoded);
    check_frame(*encoded, 12);
    assert(frames.increment_encoder_read());
    frames.close();
    assert(!frames.read(FrameConsumer::Detector, 5));
}

void physical_slots_wrap_without_corrupting_metadata() {
    FrameBuffer frames(8, 4);
    std::array<const std::uint8_t*, FrameBuffer::capacity> pointers{};
    for (std::uint64_t id = 1; id <= FrameBuffer::capacity * 5 + 17; ++id) {
        assert(publish_frame(frames, id));
        auto encoded = frames.read(FrameConsumer::Encoder);
        auto inferred = frames.read(FrameConsumer::Detector);
        assert(encoded && inferred);
        check_frame(*encoded, id);
        check_frame(*inferred, id);
        const auto slot = (id - 1) % FrameBuffer::capacity;
        if (id <= FrameBuffer::capacity)
            pointers[slot] = encoded->data;
        else
            assert(encoded->data == pointers[slot]);
        assert(encoded->data == inferred->data && frames.size() == 1);
        assert(frames.increment_encoder_read());
        assert(frames.increment_detector_read());
    }
    assert(frames.size() == 0);
    // Both cursors can revisit exactly the surviving physical window after wraparound.
    for (std::size_t count = 1; count <= FrameBuffer::capacity; ++count) {
        assert(frames.decrement_encoder_read());
        assert(frames.decrement_detector_read());
        assert(frames.size() == count);
    }
    assert(!frames.decrement_encoder_read());
    assert(!frames.decrement_detector_read());
    const auto last = FrameBuffer::capacity * 5 + 17;
    for (std::uint64_t id = last - FrameBuffer::capacity + 1; id <= last; ++id) {
        const auto* encoded = frames.read(FrameConsumer::Encoder);
        const auto* inferred = frames.read(FrameConsumer::Detector);
        assert(encoded && inferred);
        check_frame(*encoded, id);
        check_frame(*inferred, id);
        assert(frames.increment_encoder_read());
        assert(frames.increment_detector_read());
    }
    assert(frames.size() == 0);
}

void publish_wakes_both_empty_readers() {
    FrameBuffer frames(8, 4);
    std::promise<void> encoder_started;
    std::promise<void> detector_started;
    auto read = [&](FrameConsumer consumer, std::promise<void>& started) {
        started.set_value();
        const auto* frame = frames.read(consumer);
        assert(frame);
        check_frame(*frame, 17);
        const auto id = frame->metadata.frame_id;
        assert(advance_reader(frames, consumer));
        return id;
    };
    auto encoder = std::async(std::launch::async, read, FrameConsumer::Encoder,
                              std::ref(encoder_started));
    auto detector = std::async(std::launch::async, read, FrameConsumer::Detector,
                               std::ref(detector_started));
    auto encoder_ready = encoder_started.get_future();
    auto detector_ready = detector_started.get_future();
    finish_before_deadline(encoder_ready);
    finish_before_deadline(detector_ready);
    assert(encoder.wait_for(30ms) == std::future_status::timeout);
    assert(detector.wait_for(30ms) == std::future_status::timeout);
    assert(stage_frame(frames, 17));
    assert(frames.size() == 0);
    // Copying data is not publication: neither blocked reader may see it yet.
    assert(encoder.wait_for(30ms) == std::future_status::timeout);
    assert(detector.wait_for(30ms) == std::future_status::timeout);
    assert(frames.increment_write());
    assert(finish_before_deadline(encoder) == 17);
    assert(finish_before_deadline(detector) == 17);
    assert(frames.size() == 0);
}

void close_wakes_waiters_and_preserves_active_reads() {
    FrameBuffer empty(8, 4);
    auto encoder = std::async(std::launch::async, [&] {
        return empty.read(FrameConsumer::Encoder);
    });
    auto detector = std::async(std::launch::async, [&] {
        return empty.read(FrameConsumer::Detector);
    });
    assert(encoder.wait_for(30ms) == std::future_status::timeout);
    assert(detector.wait_for(30ms) == std::future_status::timeout);
    Runtime runtime;
    runtime.on_stop([&] { empty.close(); });
    runtime.fail("test worker failure");
    assert(!finish_before_deadline(encoder));
    assert(!finish_before_deadline(detector));
    assert(!publish_frame(empty, 1));
    bool failure_reported = false;
    try { runtime.rethrow_failure(); }
    catch (const std::runtime_error&) { failure_reported = true; }
    assert(failure_reported);

    FrameBuffer queued(8, 4);
    assert(publish_frame(queued, 1));
    auto held_encoder = queued.read(FrameConsumer::Encoder);
    auto held_detector = queued.read(FrameConsumer::Detector);
    assert(held_encoder && held_detector);
    assert(publish_frame(queued, 2));
    queued.close();
    queued.close();
    check_frame(*held_encoder, 1);
    check_frame(*held_detector, 1);
    assert(queued.increment_encoder_read());
    assert(queued.increment_detector_read());
    // Close does not drain pending frames to either reader.
    assert(!queued.read(FrameConsumer::Encoder));
    assert(!queued.read(FrameConsumer::Detector));
    assert(!publish_frame(queued, 3));

    FrameBuffer staged(8, 4);
    assert(stage_frame(staged, 1));
    staged.close();
    assert(!staged.increment_write());
    assert(!staged.read(FrameConsumer::Encoder));
    assert(!staged.read(FrameConsumer::Detector));
}

void write_cursor_retracts_only_unconsumed_tail_frames() {
    FrameBuffer frames(8, 4);
    assert(!frames.decrement_write());
    assert(stage_frame(frames, 1));
    assert(!frames.decrement_write());
    assert(frames.increment_write());
    assert(publish_frame(frames, 2));
    assert(publish_frame(frames, 3));
    for (std::size_t remaining = 3; remaining > 0; --remaining) {
        assert(frames.decrement_write());
        assert(frames.size() == remaining - 1);
    }
    assert(!frames.decrement_write());
    assert(publish_frame(frames, 4));
    const auto* encoded = frames.read(FrameConsumer::Encoder);
    assert(encoded);
    check_frame(*encoded, 4);
    assert(!frames.decrement_write());
    assert(frames.increment_encoder_read());
    assert(!frames.decrement_write());
    const auto* inferred = frames.read(FrameConsumer::Detector);
    assert(inferred);
    check_frame(*inferred, 4);
    assert(frames.increment_detector_read());
    assert(!frames.decrement_write());
    // Moving both readers back makes the tail unconsumed and retractable again.
    assert(frames.decrement_encoder_read());
    assert(frames.decrement_detector_read());
    assert(frames.decrement_write());
    assert(frames.size() == 0);
    assert(publish_frame(frames, 5));
    for (const auto consumer : {FrameConsumer::Encoder, FrameConsumer::Detector}) {
        const auto* frame = frames.read(consumer);
        assert(frame);
        check_frame(*frame, 5);
        assert(advance_reader(frames, consumer));
    }

    FrameBuffer earlier(8, 4);
    for (std::uint64_t id = 1; id <= 3; ++id)
        assert(publish_frame(earlier, id));
    const auto* first = earlier.read(FrameConsumer::Encoder);
    assert(first);
    // Holding an earlier frame does not prevent retracting a different tail slot.
    assert(earlier.decrement_write());
    assert(earlier.decrement_write());
    assert(!earlier.decrement_write());
    check_frame(*first, 1);
    assert(earlier.increment_encoder_read());
    earlier.close();
}

void read_cursors_revisit_history_but_not_active_or_overwritten_slots() {
    FrameBuffer frames(8, 4);
    assert(!frames.decrement_encoder_read());
    assert(!frames.decrement_detector_read());
    assert(publish_frame(frames, 1));
    assert(publish_frame(frames, 2));
    for (const auto consumer : {FrameConsumer::Encoder, FrameConsumer::Detector}) {
        const auto* first = frames.read(consumer);
        assert(first);
        check_frame(*first, 1);
        assert(!rewind_reader(frames, consumer));
        assert(advance_reader(frames, consumer));
        assert(rewind_reader(frames, consumer));
        for (std::uint64_t id = 1; id <= 2; ++id) {
            const auto* frame = frames.read(consumer);
            assert(frame);
            check_frame(*frame, id);
            if (id == 1)
                assert(frame == first);
            assert(advance_reader(frames, consumer));
        }
    }
    assert(frames.size() == 0);

    FrameBuffer wrapped(8, 4);
    for (std::uint64_t id = 1; id <= FrameBuffer::capacity; ++id)
        assert(publish_frame(wrapped, id));
    for (const auto consumer : {FrameConsumer::Encoder, FrameConsumer::Detector}) {
        const auto* first = wrapped.read(consumer);
        assert(first);
        check_frame(*first, 1);
        assert(advance_reader(wrapped, consumer));
    }
    // The staged write already owns slot zero, even before its cursor is published.
    assert(stage_frame(wrapped, FrameBuffer::capacity + 1));
    assert(wrapped.size() == FrameBuffer::capacity - 1);
    assert(!wrapped.decrement_encoder_read());
    assert(!wrapped.decrement_detector_read());
    assert(wrapped.increment_write());
    assert(!wrapped.decrement_encoder_read());
    assert(!wrapped.decrement_detector_read());
    for (std::uint64_t id = 2; id <= FrameBuffer::capacity + 1; ++id) {
        for (const auto consumer : {FrameConsumer::Encoder, FrameConsumer::Detector}) {
            const auto* frame = wrapped.read(consumer);
            assert(frame);
            check_frame(*frame, id);
            assert(advance_reader(wrapped, consumer));
        }
    }
    assert(wrapped.size() == 0);
}

void tail_retraction_races_safely_with_acquiring_a_read_pointer() {
    for (unsigned iteration = 0; iteration < 64; ++iteration) {
        FrameBuffer frames(8, 4);
        assert(publish_frame(frames, 1));
        std::atomic_bool start{false};
        std::promise<void> finish;
        const auto may_finish = finish.get_future().share();
        auto encoder = std::async(std::launch::async, [&] {
            while (!start.load(std::memory_order_acquire))
                std::this_thread::yield();
            const auto* frame = frames.read(FrameConsumer::Encoder);
            assert(frame);
            const auto id = frame->metadata.frame_id;
            check_frame(*frame, id);
            may_finish.wait();
            check_frame(*frame, id);
            assert(frames.increment_encoder_read());
            return id;
        });
        auto writer = std::async(std::launch::async, [&] {
            while (!start.load(std::memory_order_acquire))
                std::this_thread::yield();
            return frames.decrement_write();
        });
        start.store(true, std::memory_order_release);
        const bool retracted = finish_before_deadline(writer);
        if (retracted)
            assert(publish_frame(frames, 2));
        finish.set_value();
        const auto expected = retracted ? 2 : 1;
        assert(finish_before_deadline(encoder) == static_cast<std::uint64_t>(expected));
        const auto* inferred = frames.read(FrameConsumer::Detector);
        assert(inferred);
        check_frame(*inferred, expected);
        assert(frames.increment_detector_read());
        assert(frames.size() == 0);
    }
}

void tail_retraction_races_safely_with_skipping_backlog() {
    constexpr std::uint64_t backlog = 20;
    for (unsigned iteration = 0; iteration < 64; ++iteration) {
        FrameBuffer frames(8, 4);
        for (std::uint64_t id = 1; id <= backlog; ++id)
            assert(publish_frame(frames, id));
        std::atomic_bool start{false};
        std::promise<void> retraction_complete;
        const auto retracted = retraction_complete.get_future().share();
        auto detector = std::async(std::launch::async, [&] {
            while (!start.load(std::memory_order_acquire))
                std::this_thread::yield();
            const auto* frame = frames.read(FrameConsumer::Detector, 5);
            if (!frame)
                return std::uint64_t{0};
            const auto id = frame->metadata.frame_id;
            retracted.wait();
            check_frame(*frame, id);
            assert(frames.increment_detector_read());
            return id;
        });

        start.store(true, std::memory_order_release);
        auto retained = backlog;
        while (frames.decrement_write())
            --retained;
        if (retained == 0)
            frames.close();
        retraction_complete.set_value();
        const auto id = finish_before_deadline(detector);
        assert(retained == 0 ? id == 0 : id > 0 && id <= retained);
    }
}

void overwrite_races_safely_with_rewinding_to_the_same_slot() {
    for (unsigned iteration = 0; iteration < 64; ++iteration) {
        FrameBuffer frames(8, 4);
        for (std::uint64_t id = 1; id <= FrameBuffer::capacity; ++id)
            assert(publish_frame(frames, id));
        assert(frames.read(FrameConsumer::Encoder));
        assert(frames.increment_encoder_read());
        assert(frames.read(FrameConsumer::Detector));
        assert(frames.increment_detector_read());
        std::atomic_bool start{false};
        std::promise<void> finish;
        const auto may_finish = finish.get_future().share();
        auto encoder = std::async(std::launch::async, [&] {
            while (!start.load(std::memory_order_acquire))
                std::this_thread::yield();
            const bool rewound = frames.decrement_encoder_read();
            if (rewound) {
                const auto* frame = frames.read(FrameConsumer::Encoder);
                assert(frame);
                check_frame(*frame, 1);
                may_finish.wait();
                check_frame(*frame, 1);
                assert(frames.increment_encoder_read());
            }
            return rewound;
        });
        auto writer = std::async(std::launch::async, [&] {
            while (!start.load(std::memory_order_acquire))
                std::this_thread::yield();
            return stage_frame(frames, FrameBuffer::capacity + 1);
        });
        start.store(true, std::memory_order_release);
        const bool written = finish_before_deadline(writer);
        finish.set_value();
        const bool rewound = finish_before_deadline(encoder);
        assert(!(written && rewound));
        if (written)
            assert(frames.increment_write());
        for (const auto consumer : {FrameConsumer::Encoder, FrameConsumer::Detector}) {
            const auto* frame = frames.read(consumer);
            assert(frame);
            check_frame(*frame, 2);
            assert(advance_reader(frames, consumer));
        }
        frames.close();
    }
}

void close_races_with_publish_without_stranding_readers() {
    for (unsigned iteration = 0; iteration < 64; ++iteration) {
        FrameBuffer frames(8, 4);
        std::atomic_bool start{false};
        auto read = [&](FrameConsumer consumer) {
            const auto* frame = frames.read(consumer);
            if (frame) {
                check_frame(*frame, 1);
                assert(advance_reader(frames, consumer));
            }
            return frame != nullptr;
        };
        auto encoder = std::async(std::launch::async, read, FrameConsumer::Encoder);
        auto detector = std::async(std::launch::async, read, FrameConsumer::Detector);
        auto producer = std::async(std::launch::async, [&] {
            while (!start.load(std::memory_order_acquire))
                std::this_thread::yield();
            return publish_frame(frames, 1);
        });
        auto closer = std::async(std::launch::async, [&] {
            while (!start.load(std::memory_order_acquire))
                std::this_thread::yield();
            frames.close();
        });
        start.store(true, std::memory_order_release);
        const auto published = finish_before_deadline(producer);
        finish_before_deadline(closer);
        const auto encoded = finish_before_deadline(encoder);
        const auto inferred = finish_before_deadline(detector);
        assert(published || (!encoded && !inferred));
        assert(!publish_frame(frames, 2));
        assert(!frames.read(FrameConsumer::Encoder));
        assert(!frames.read(FrameConsumer::Detector));
    }
}

void concurrent_broadcast_preserves_every_successful_publication() {
    FrameBuffer frames(8, 4);
    const FrameBuffer& view = frames;
    constexpr std::size_t successful_frames = FrameBuffer::capacity * 10;
    std::vector<std::uint64_t> initial;
    for (std::uint64_t id = 1; id <= FrameBuffer::capacity; ++id) {
        assert(publish_frame(frames, id));
        initial.push_back(id);
    }
    // Force a rejected ID; publication sequence must remain distinct from frame ID.
    assert(!publish_frame(frames, FrameBuffer::capacity + 1));
    std::atomic_bool sampling{true};
    std::promise<void> sampling_started;
    auto observer = std::async(std::launch::async, [&] {
        assert(view.size() == FrameBuffer::capacity);
        sampling_started.set_value();
        std::size_t samples = 0;
        while (sampling.load(std::memory_order_relaxed)) {
            assert(view.size() <= FrameBuffer::capacity);
            ++samples;
            std::this_thread::yield();
        }
        return samples;
    });
    auto observer_ready = sampling_started.get_future();
    finish_before_deadline(observer_ready);
    auto reader = [&](FrameConsumer consumer) {
        std::vector<std::uint64_t> received;
        received.reserve(successful_frames);
        for (std::size_t i = 0; i < successful_frames; ++i) {
            const auto* frame = frames.read(consumer);
            assert(frame);
            const auto id = frame->metadata.frame_id;
            assert(received.empty() || received.back() < id);
            check_frame(*frame, id);
            if (consumer == FrameConsumer::Detector && i % 7 == 0)
                std::this_thread::sleep_for(30us);
            else if (i % 13 == 0)
                std::this_thread::yield();
            // A concurrent writer cannot mutate a frame before both readers finish.
            check_frame(*frame, id);
            received.push_back(id);
            assert(advance_reader(frames, consumer));
        }
        return received;
    };
    auto encoder = std::async(std::launch::async, reader, FrameConsumer::Encoder);
    auto detector = std::async(std::launch::async, reader, FrameConsumer::Detector);
    auto producer = std::async(std::launch::async, [&, accepted = std::move(initial)]() mutable {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        for (std::uint64_t id = FrameBuffer::capacity + 2; accepted.size() < successful_frames; ++id) {
            assert(std::chrono::steady_clock::now() < deadline);
            if (publish_frame(frames, id))
                accepted.push_back(id);
            else
                std::this_thread::yield();
        }
        return accepted;
    });
    const auto accepted = finish_before_deadline(producer);
    const auto encoded = finish_before_deadline(encoder);
    const auto inferred = finish_before_deadline(detector);
    sampling.store(false, std::memory_order_relaxed);
    assert(finish_before_deadline(observer) > 0);
    assert(encoded == accepted && inferred == accepted);
    assert(accepted.size() == successful_frames);
    assert(accepted[FrameBuffer::capacity] > FrameBuffer::capacity + 1);
    assert(view.size() == 0);
    frames.close();
}

}  // namespace lingmu

int main() {
    static_assert(FrameBuffer::capacity == 300);
    // Includes direct read calls: even a broken wakeup must fail within a deadline.
    std::promise<void> finished;
    auto watchdog = std::async(std::launch::async, [done = finished.get_future()]() mutable {
        if (done.wait_for(20s) != std::future_status::ready) {
            std::cerr << "FrameBuffer test exceeded its 20-second deadline\n";
            std::abort();
        }
    });
    full_buffer_rejects_new_frames();
    both_readers_must_finish_before_reuse();
    explicit_completion_guards_reader_progress();
    readers_have_independent_fifo_progress();
    readers_skip_half_of_their_published_backlog_above_threshold();
    physical_slots_wrap_without_corrupting_metadata();
    publish_wakes_both_empty_readers();
    close_wakes_waiters_and_preserves_active_reads();
    write_cursor_retracts_only_unconsumed_tail_frames();
    read_cursors_revisit_history_but_not_active_or_overwritten_slots();
    tail_retraction_races_safely_with_acquiring_a_read_pointer();
    tail_retraction_races_safely_with_skipping_backlog();
    overwrite_races_safely_with_rewinding_to_the_same_slot();
    close_races_with_publish_without_stranding_readers();
    concurrent_broadcast_preserves_every_successful_publication();
    finished.set_value();
    watchdog.get();
    std::cout << "Frame FIFO broadcast, drop-new overflow, explicit read completion, wraparound, "
                 "concurrent occupancy and shutdown verified\n";
}
