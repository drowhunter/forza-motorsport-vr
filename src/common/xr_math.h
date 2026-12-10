#pragma once

#include <openxr/openxr.h>

#include <cmath>

// Small quaternion/matrix helpers. OpenXR is right-handed, Y up, -Z forward.
// The EGO engine's convention is not known until Phase 4 of plan.md is done,
// so the conversion into game space lives in memory/camera.cpp, not here --
// everything in this header stays in plain OpenXR space.
namespace fmvr::xrmath {

struct Vec3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

// Row-major 3x3, m[row * 3 + column].
struct Mat3 {
    float m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
};

inline XrQuaternionf Identity() {
    return XrQuaternionf{0.0f, 0.0f, 0.0f, 1.0f};
}

inline XrQuaternionf Multiply(const XrQuaternionf& a, const XrQuaternionf& b) {
    return XrQuaternionf{
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    };
}

inline XrQuaternionf Conjugate(const XrQuaternionf& q) {
    return XrQuaternionf{-q.x, -q.y, -q.z, q.w};
}

inline XrQuaternionf Normalize(const XrQuaternionf& q) {
    const float length =
        std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (length <= 1e-8f) {
        return Identity();
    }
    const float inverse = 1.0f / length;
    return XrQuaternionf{q.x * inverse, q.y * inverse, q.z * inverse,
                         q.w * inverse};
}

inline XrQuaternionf FromAxisAngle(const Vec3& axis, float radians) {
    const float half = radians * 0.5f;
    const float s = std::sin(half);
    return XrQuaternionf{axis.x * s, axis.y * s, axis.z * s, std::cos(half)};
}

inline Vec3 Rotate(const XrQuaternionf& q, const Vec3& v) {
    // v + 2 * cross(q.xyz, cross(q.xyz, v) + q.w * v)
    const Vec3 u{q.x, q.y, q.z};
    const Vec3 t{2.0f * (u.y * v.z - u.z * v.y), 2.0f * (u.z * v.x - u.x * v.z),
                 2.0f * (u.x * v.y - u.y * v.x)};
    return Vec3{v.x + q.w * t.x + (u.y * t.z - u.z * t.y),
                v.y + q.w * t.y + (u.z * t.x - u.x * t.z),
                v.z + q.w * t.z + (u.x * t.y - u.y * t.x)};
}

inline Mat3 ToMatrix3(const XrQuaternionf& q) {
    const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;

    Mat3 result;
    result.m[0] = 1.0f - 2.0f * (yy + zz);
    result.m[1] = 2.0f * (xy - wz);
    result.m[2] = 2.0f * (xz + wy);
    result.m[3] = 2.0f * (xy + wz);
    result.m[4] = 1.0f - 2.0f * (xx + zz);
    result.m[5] = 2.0f * (yz - wx);
    result.m[6] = 2.0f * (xz - wy);
    result.m[7] = 2.0f * (yz + wx);
    result.m[8] = 1.0f - 2.0f * (xx + yy);
    return result;
}

// Yaw about Y, pitch about X, roll about Z, in radians.
inline void ToEuler(const XrQuaternionf& q, float* yaw, float* pitch,
                    float* roll) {
    const float sinPitch = 2.0f * (q.w * q.x - q.y * q.z);
    if (sinPitch >= 0.99999f) {
        *pitch = 1.57079633f;
        *yaw = std::atan2(2.0f * (q.x * q.y + q.w * q.z),
                          1.0f - 2.0f * (q.y * q.y + q.z * q.z));
        *roll = 0.0f;
        return;
    }
    if (sinPitch <= -0.99999f) {
        *pitch = -1.57079633f;
        *yaw = std::atan2(2.0f * (q.x * q.y + q.w * q.z),
                          1.0f - 2.0f * (q.y * q.y + q.z * q.z));
        *roll = 0.0f;
        return;
    }
    *pitch = std::asin(sinPitch);
    *yaw = std::atan2(2.0f * (q.w * q.y + q.x * q.z),
                      1.0f - 2.0f * (q.x * q.x + q.y * q.y));
    *roll = std::atan2(2.0f * (q.w * q.z + q.x * q.y),
                       1.0f - 2.0f * (q.x * q.x + q.z * q.z));
}

inline XrQuaternionf FromEuler(float yaw, float pitch, float roll) {
    const XrQuaternionf y = FromAxisAngle({0.0f, 1.0f, 0.0f}, yaw);
    const XrQuaternionf x = FromAxisAngle({1.0f, 0.0f, 0.0f}, pitch);
    const XrQuaternionf z = FromAxisAngle({0.0f, 0.0f, 1.0f}, roll);
    return Multiply(Multiply(y, x), z);
}

// Only the yaw component, used for recentring without tilting the horizon.
inline XrQuaternionf YawOnly(const XrQuaternionf& q) {
    float yaw = 0.0f, pitch = 0.0f, roll = 0.0f;
    ToEuler(q, &yaw, &pitch, &roll);
    return FromAxisAngle({0.0f, 1.0f, 0.0f}, yaw);
}

// Vertical field of view in degrees, for logging and for feeding the engine's
// own scalar FOV slider.
inline float VerticalFovDegrees(const XrFovf& fov) {
    constexpr float kRadToDeg = 57.2957795f;
    return (std::fabs(fov.angleUp) + std::fabs(fov.angleDown)) * kRadToDeg;
}

// Asymmetric perspective projection, row-major, reverse-Z optional.
// Kept for Phase 6 (true stereo) where the engine's projection matrix has to
// be replaced outright.
inline void ProjectionFromFov(const XrFovf& fov, float nearZ, float farZ,
                              float out[16]) {
    const float left = std::tan(fov.angleLeft);
    const float right = std::tan(fov.angleRight);
    const float down = std::tan(fov.angleDown);
    const float up = std::tan(fov.angleUp);

    const float width = right - left;
    const float height = up - down;
    const float depth = farZ - nearZ;

    for (int i = 0; i < 16; ++i) {
        out[i] = 0.0f;
    }
    out[0] = 2.0f / width;
    out[2] = (right + left) / width;
    out[5] = 2.0f / height;
    out[6] = (up + down) / height;
    out[10] = -(farZ + nearZ) / depth;
    out[11] = -(2.0f * farZ * nearZ) / depth;
    out[14] = -1.0f;
}

}  // namespace fmvr::xrmath
