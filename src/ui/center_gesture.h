#pragma once

#include <cstdint>

namespace fmvr::ui12 {

struct CenterGestureEvents {
    bool capture = false;
    bool recenter = false;
};

class CenterGesture {
public:
    CenterGestureEvents Update(int binding, bool down, std::uint64_t now, bool enabled,
                               bool cancel = false) {
        CenterGestureEvents events{};
        if (binding != binding_ || !enabled || cancel) {
            binding_ = binding;
            previousDown_ = down;
            active_ = captured_ = false;
            awaitingRelease_ = down || !enabled;
            return events;
        }
        if (awaitingRelease_) {
            awaitingRelease_ = down;
            previousDown_ = down;
            return events;
        }
        if (down && !previousDown_) {
            since_ = now;
            active_ = true;
            captured_ = false;
        }
        if (down && active_ && !captured_ && now - since_ >= 1000) {
            events.capture = true;
            captured_ = true;
        }
        if (!down && previousDown_) {
            events.recenter = active_;
            active_ = captured_ = false;
        }
        previousDown_ = down;
        return events;
    }

private:
    int binding_ = -1;
    bool previousDown_ = false;
    bool active_ = false;
    bool captured_ = false;
    bool awaitingRelease_ = false;
    std::uint64_t since_ = 0;
};

}  // namespace fmvr::ui12
