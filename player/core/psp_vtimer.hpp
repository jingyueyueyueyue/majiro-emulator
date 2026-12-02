#pragma once
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace majiro::psp_host {
// PSP VTimer-compatible elapsed microseconds backed by an actual monotonic
// target clock. Display callbacks and game-frame counts never enter this type.
class VirtualTimer {
    std::uint32_t generation_ = 0;
    std::uint64_t value_ = 0, anchor_ = 0;
    bool exists_ = false, running_ = false;
    void require(std::uint32_t generation) const {
        if (!exists_ || generation != generation_)
            throw std::runtime_error("stale or absent PSP virtual timer");
    }
    std::uint64_t current(std::uint64_t now) const {
        if (running_ && now < anchor_)
            throw std::runtime_error("target monotonic timer moved backwards");
        return value_ + (running_ ? now - anchor_ : 0);
    }
public:
    std::uint32_t create(std::uint64_t now) {
        if (exists_) throw std::runtime_error("PSP virtual timer already exists");
        if (generation_ == std::uint32_t(std::numeric_limits<std::int32_t>::max()))
            throw std::runtime_error("PSP virtual timer generation exhausted");
        ++generation_; value_ = 0; anchor_ = now; exists_ = true; running_ = false;
        return generation_;
    }
    void start(std::uint32_t generation, std::uint64_t now) {
        require(generation);
        if (running_) throw std::runtime_error("PSP virtual timer already running");
        anchor_ = now; running_ = true;
    }
    void stop(std::uint32_t generation, std::uint64_t now) {
        require(generation);
        if (!running_) throw std::runtime_error("PSP virtual timer already stopped");
        value_ = current(now); anchor_ = now; running_ = false;
    }
    std::uint64_t read(std::uint32_t generation, std::uint64_t now) const {
        require(generation); return current(now);
    }
    std::uint64_t set(std::uint32_t generation, std::uint64_t now, std::uint64_t value) {
        require(generation);
        const auto previous = current(now);
        value_ = value; anchor_ = now;
        return previous;
    }
    bool running(std::uint32_t generation) const { require(generation); return running_; }
    void erase(std::uint32_t generation) { require(generation); clear(); }
    void clear() { value_ = anchor_ = 0; exists_ = running_ = false; }
};
}
