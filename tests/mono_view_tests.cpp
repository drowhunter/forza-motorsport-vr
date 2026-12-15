#include <cmath>
#include <cstdio>

#include "openxr/mono_view.h"

using namespace fmvr::xr12::mono;

namespace {
int g_failures = 0;
void Check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++g_failures;
    }
}
bool Near(float a, float b) {
    return std::fabs(a - b) < 1e-4f;
}
}  // namespace

int main() {
    XrPosef left{{0, 0.3826834f, 0, 0.9238795f}, {-0.032f, 1.6f, 0.1f}};
    XrPosef right{{0, 0.3826834f, 0, 0.9238795f}, {0.032f, 1.6f, 0.1f}};
    XrPosef c = CentrePose(left, right);
    Check(Near(c.position.x, 0.0f) && Near(c.position.y, 1.6f) && Near(c.position.z, 0.1f),
          "centre position is the midpoint");
    Check(Near(c.orientation.y, 0.3826834f) && Near(c.orientation.w, 0.9238795f),
          "centre keeps a shared orientation");

    right.orientation = XrQuaternionf{0, -0.3826834f, 0, -0.9238795f};
    c = CentrePose(left, right);
    Check(Near(std::fabs(c.orientation.w), 0.9238795f), "sign-flipped quaternion averaged");

    const XrFovf l{-0.94f, 0.75f, 0.85f, -0.90f};
    const XrFovf r{-0.75f, 0.94f, 0.87f, -0.88f};
    float tanH = 0.0f;
    float tanV = 0.0f;
    UnionTangents(l, r, &tanH, &tanV);
    Check(Near(tanH, std::tan(0.94f)), "union horizontal covers the widest side");
    Check(Near(tanV, std::tan(0.90f)), "union vertical covers the widest side");

    const SubRect a = EyeSubRect(l, tanH, tanV);
    const SubRect b = EyeSubRect(r, tanH, tanV);
    Check(Near(a.left, 0.0f) && a.right < 1.0f && a.top >= 0.0f && Near(a.bottom, 1.0f),
          "left eye rect");
    Check(Near(b.right, 1.0f) && Near(a.left, 1.0f - b.right) && Near(a.right, 1.0f - b.left),
          "right eye rect mirrors the left");

    const XrVector3f still = NeckShift(XrQuaternionf{0, 0, 0, 1});
    Check(Near(still.x, 0.0f) && Near(still.y, 0.0f) && Near(still.z, 0.0f),
          "no neck shift looking ahead");
    // 90 degrees left: the eyes swing from ahead of the neck to its left.
    const XrVector3f turned = NeckShift(XrQuaternionf{0, 0.7071068f, 0, 0.7071068f});
    Check(Near(turned.x, -kNeckToEyesForward) && Near(turned.y, 0.0f) &&
              Near(turned.z, kNeckToEyesForward),
          "turning left carries the eyes left and back");
    // 90 degrees down: the eyes drop and come forward of where they were.
    const XrVector3f down = NeckShift(XrQuaternionf{-0.7071068f, 0, 0, 0.7071068f});
    Check(Near(down.x, 0.0f) && Near(down.y, -kNeckToEyesUp - kNeckToEyesForward) &&
              Near(down.z, kNeckToEyesForward - kNeckToEyesUp),
          "looking down carries the eyes down");

    std::printf(g_failures == 0 ? "all mono view tests passed\n" : "%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
