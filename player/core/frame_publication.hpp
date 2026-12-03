#pragma once
#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace majiro::render {
// Only the producer acquires slots. The owner queue holds the other references
// until presentation ends, so a slot cannot be reused while SDL reads it.
// Two owner tasks, one staged frame, one running task and one producer require
// at most five slots. Only busy pipelines allocate the additional slot.
// Slot mutexes establish happens-before for recycled vector mutations; the
// relaxed shared_ptr reference count alone only establishes exclusive lifetime.
class FramePublication {
public:
    struct Frame { std::vector<uint8_t> pixels; std::mutex mutex; };
    using Lease = std::shared_ptr<Frame>;
private:
    std::vector<Lease> slots_;
    Lease acquire() {
        for (auto& frame : slots_) if (frame.use_count() == 1) return frame;
        if (slots_.size() == 5) throw std::runtime_error("frame publication queue exceeded");
        slots_.push_back(std::make_shared<Frame>());
        return slots_.back();
    }
public:
    uint64_t copied_frames = 0, owned_frames = 0, copied_bytes = 0;
    Lease copy(const std::vector<uint8_t>& pixels) {
        auto frame = acquire();
        std::lock_guard lock(frame->mutex);
        frame->pixels.assign(pixels.begin(), pixels.end());
        ++copied_frames; copied_bytes += pixels.size();
        return frame;
    }
    Lease transfer(std::vector<uint8_t>& pixels) {
        auto frame = acquire();
        std::lock_guard lock(frame->mutex);
        frame->pixels.swap(pixels);
        ++owned_frames;
        return frame;
    }
    void clear() { slots_.clear(); copied_frames = owned_frames = copied_bytes = 0; }
};
}
