#pragma once

#include <openxr/openxr.h>

#include <array>
#include <cmath>
#include <cstdint>

namespace fmvr::xr12 {

struct PairGeometry {
    std::uint64_t generation = 0;
    unsigned width = 0;
    unsigned height = 0;
    int format = 0;
    float tanHorizontal = 0;
    float tanVertical = 0;
    float worldScale = 0;
    std::array<float, 3> seat{};
};

struct PairEye {
    std::uint64_t source = 0;
    int eye = 0;
    PairGeometry geometry;
    XrPosef pose{};
    XrFovf fov{};
    XrFovf otherFov{};
};

inline bool SameFov(const XrFovf& a, const XrFovf& b) {
    return a.angleLeft == b.angleLeft && a.angleRight == b.angleRight &&
           a.angleUp == b.angleUp && a.angleDown == b.angleDown;
}

inline bool SameGeometry(const PairGeometry& a, const PairGeometry& b) {
    return a.generation == b.generation && a.width == b.width && a.height == b.height &&
           a.format == b.format && a.tanHorizontal == b.tanHorizontal &&
           a.tanVertical == b.tanVertical && a.worldScale == b.worldScale && a.seat == b.seat;
}

class AfrPair {
public:
    enum class Result { Pending, Complete, Invalid };

    Result Push(const PairEye& frame) {
        if (frame.source == 0 || frame.geometry.width == 0 || frame.geometry.height == 0 ||
            !std::isfinite(frame.geometry.tanHorizontal) || frame.geometry.tanHorizontal <= 0 ||
            !std::isfinite(frame.geometry.tanVertical) || frame.geometry.tanVertical <= 0 ||
            (!pending_ && (frame.eye != 0 || (completed_ != 0 && frame.source != completed_ + 1))) ||
            (pending_ && (frame.eye != 1 || frame.source != eyes_[0].source + 1 ||
                          !SameGeometry(frame.geometry, eyes_[0].geometry) ||
                          !SameFov(frame.fov, eyes_[0].otherFov) ||
                          !SameFov(frame.otherFov, eyes_[0].fov)))) {
            Reset();
            return Result::Invalid;
        }
        eyes_[frame.eye] = frame;
        pending_ = frame.eye == 0;
        if (!pending_) completed_ = frame.source;
        return pending_ ? Result::Pending : Result::Complete;
    }

    void Reset() {
        pending_ = false;
        completed_ = 0;
    }
    bool Pending() const { return pending_; }
    int NextEye() const { return pending_ ? 1 : 0; }
    const std::array<PairEye, 2>& Eyes() const { return eyes_; }

private:
    bool pending_ = false;
    std::uint64_t completed_ = 0;
    std::array<PairEye, 2> eyes_{};
};

}  // namespace fmvr::xr12
