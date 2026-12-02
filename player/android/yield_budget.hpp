#pragma once
#include <cstdint>

namespace majiro::android_host {
// A zero-duration script wait yields to the host event loop. Bound immediate
// continuations so a script polling an external event cannot spin indefinitely.
class YieldBudget {
    uint64_t began_ = 0;
    unsigned slices_ = 0;
public:
    void reset() { slices_ = 0; }
    bool immediate(uint64_t now) {
        if (!slices_) began_ = now;
        if (slices_ >= 4 || now - began_ >= 2) {
            reset();
            return false;
        }
        ++slices_;
        return true;
    }
};
}
