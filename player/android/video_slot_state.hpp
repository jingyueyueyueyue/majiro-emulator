#pragma once
#include <array>
#include <stdexcept>

namespace majiro::android_host::video_shared {
// CPU ownership only. GL fences protect completed GPU use separately.
class SlotState {
    struct Slot { int readers = 0, sequence = 0; bool writing = false; };
    std::array<Slot, 3> slots_{};
    int latest_ = -1, sequence_ = 0;
    bool closed_ = false;
public:
    int writable() {
        if (closed_) return -1;
        for (int i = 0; i < int(slots_.size()); ++i)
            if (i != latest_ && !slots_[i].readers && !slots_[i].writing) {
                slots_[i].writing = true; return i;
            }
        return -1;
    }
    void publish(int slot, int sequence) {
        if (closed_ || slot < 0 || slot >= 3 || !slots_[slot].writing || sequence <= sequence_)
            throw std::logic_error("invalid shared movie publication");
        slots_[slot].writing = false; slots_[slot].sequence = sequence;
        latest_ = slot; sequence_ = sequence;
    }
    int acquire() {
        if (closed_ || latest_ < 0) return -1;
        ++slots_[latest_].readers; return latest_;
    }
    void release(int slot) {
        if (slot < 0 || slot >= 3 || slots_[slot].readers <= 0)
            throw std::logic_error("invalid shared movie lease release");
        --slots_[slot].readers;
    }
    void close() {
        closed_ = true; latest_ = -1;
        for (auto& slot : slots_) slot.writing = false;
    }
    bool closed() const { return closed_; }
    bool idle() const {
        for (const auto& slot : slots_) if (slot.readers || slot.writing) return false;
        return true;
    }
};
}
