#pragma once

#include <openxr/openxr.h>

#include <cmath>
#include <initializer_list>

namespace fmvr::xr12::mono {

inline XrPosef CentrePose(const XrPosef& left, const XrPosef& right) {
    XrQuaternionf a = left.orientation;
    XrQuaternionf b = right.orientation;
    if (a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0.0f) {
        b = XrQuaternionf{-b.x, -b.y, -b.z, -b.w};
    }
    XrQuaternionf q{a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w};
    const float length = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (length > 1e-6f) {
        q = XrQuaternionf{q.x / length, q.y / length, q.z / length, q.w / length};
    } else {
        q = a;
    }
    XrPosef centre;
    centre.orientation = q;
    centre.position = XrVector3f{(left.position.x + right.position.x) * 0.5f,
                                 (left.position.y + right.position.y) * 0.5f,
                                 (left.position.z + right.position.z) * 0.5f};
    return centre;
}

// The point between the eyes sits above and ahead of the neck the head turns
// about, so every turn also carries the eyes sideways (about 3 cm for a 20
// degree turn). In stereo the eyes' depth cue explains that step as parallax;
// in mono both eyes see the same picture, everything looks far away, and the
// near car interior sweeping across it reads as the view sliding along with
// the turn. NeckShift is that step for a head orientation in recentred space
// (looking straight ahead = identity). Mono subtracts it from the head's
// position, so turning the head only turns the view while leaning still moves
// it.
constexpr float kNeckToEyesUp = 0.075f;
constexpr float kNeckToEyesForward = 0.0805f;

inline XrVector3f NeckShift(const XrQuaternionf& q) {
    // Rotate (0, up, -forward) by q: v + 2 * cross(q.xyz, cross(q.xyz, v) + q.w * v).
    const float vx = 0.0f, vy = kNeckToEyesUp, vz = -kNeckToEyesForward;
    const float tx = 2.0f * (q.y * vz - q.z * vy);
    const float ty = 2.0f * (q.z * vx - q.x * vz);
    const float tz = 2.0f * (q.x * vy - q.y * vx);
    const float rx = vx + q.w * tx + (q.y * tz - q.z * ty);
    const float ry = vy + q.w * ty + (q.z * tx - q.x * tz);
    const float rz = vz + q.w * tz + (q.x * ty - q.y * tx);
    return XrVector3f{rx - vx, ry - vy, rz - vz};
}

inline void UnionTangents(const XrFovf& left, const XrFovf& right, float* tanH, float* tanV) {
    float h = 0.0f;
    float v = 0.0f;
    for (const XrFovf* fov : {&left, &right}) {
        h = (std::fmax)(h, (std::fmax)(std::fabs(std::tan(fov->angleLeft)),
                                       std::fabs(std::tan(fov->angleRight))));
        v = (std::fmax)(v, (std::fmax)(std::fabs(std::tan(fov->angleUp)),
                                       std::fabs(std::tan(fov->angleDown))));
    }
    *tanH = h;
    *tanV = v;
}

struct SubRect {
    float left = 0.0f;
    float right = 1.0f;
    float top = 0.0f;
    float bottom = 1.0f;
};

inline SubRect EyeSubRect(const XrFovf& fov, float tanH, float tanV) {
    SubRect r;
    r.left = (tanH + std::tan(fov.angleLeft)) / (2.0f * tanH);
    r.right = (tanH + std::tan(fov.angleRight)) / (2.0f * tanH);
    r.top = (tanV - std::tan(fov.angleUp)) / (2.0f * tanV);
    r.bottom = (tanV - std::tan(fov.angleDown)) / (2.0f * tanV);
    return r;
}

}  // namespace fmvr::xr12::mono
