#pragma once
#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

namespace majiro::render {
// Only the producer acquires slots. The owner queue holds the other references
// until presentation ends, so a slot cannot be reused while SDL reads it.
// Two queued tasks, one staged, one running and one producer can coexist
// with the displayed frame and a distinct unzoomed client for legacy home.
// Slots are allocated only when all existing buffers are still in use.
// Slot mutexes establish happens-before for recycled vector mutations; the
// relaxed shared_ptr reference count alone only establishes exclusive lifetime.
class FramePublication {
public:
    struct Frame { std::vector<uint8_t> pixels; std::mutex mutex; };
    using Lease = std::shared_ptr<Frame>;
    // The owner reads a slot in place until it replaces the displayed frame.
    // Release the lock before dropping the lease so reuse is synchronized.
    class Reader {
        Lease frame_;
        std::unique_lock<std::mutex> lock_;
    public:
        explicit Reader(Lease frame):frame_(std::move(frame)),lock_(frame_->mutex){}
        const std::vector<uint8_t>& pixels() const {return frame_->pixels;}
    };
private:
    std::vector<Lease> slots_;
    Lease acquire() {
        for (auto& frame : slots_) if (frame.use_count() == 1) return frame;
        if (slots_.size() == 7) throw std::runtime_error("frame publication queue exceeded");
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
    // Suspension runs on the owner between completed worker ticks. Keep the
    // displayed, staged and legacy-client leases, release idle RGBA storage.
    void trim_idle() {
        std::erase_if(slots_, [](const Lease& frame){return frame.use_count()==1;});
    }
    void clear() { slots_.clear(); copied_frames = owned_frames = copied_bytes = 0; }
};
}
