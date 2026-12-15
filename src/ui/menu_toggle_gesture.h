#pragma once

namespace fmvr::ui12 {

class MenuToggleGesture {
public:
    bool Update(bool sticks, bool externalMenu) {
        const bool pressed = sticks && !down_;
        down_ = sticks;
        if (externalMenu) {
            waitForRelease_ = true;
            return pressed;
        }
        // The external overlay may mask XInput until it closes.
        if (waitForRelease_) {
            if (!sticks) waitForRelease_ = false;
            return false;
        }
        return pressed;
    }

private:
    bool down_ = false;
    bool waitForRelease_ = false;
};

}  // namespace fmvr::ui12
