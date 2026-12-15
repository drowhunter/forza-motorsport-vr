#include "openxr/afr_pair.h"

#include <cstdio>
#include <limits>

using namespace fmvr::xr12;

namespace {
int failures = 0;
void Check(bool result, const char* message) {
    if (!result) {
        std::printf("FAIL: %s\n", message);
        ++failures;
    }
}

PairEye Frame(std::uint64_t source, int eye) {
    PairEye result;
    result.source = source;
    result.eye = eye;
    result.geometry = {1, 2880, 2880, 29, 1.4f, 1.4f, 1.0f, {0, 0, 0}};
    result.pose = {{0, 0, 0, 1}, {static_cast<float>(source), 1.6f, 0}};
    const XrFovf left{-0.94f, 0.75f, 0.85f, -0.90f};
    const XrFovf right{-0.75f, 0.94f, 0.85f, -0.90f};
    result.fov = eye == 0 ? left : right;
    result.otherFov = eye == 0 ? right : left;
    return result;
}

void RejectChange(const PairEye& changed, const char* message) {
    AfrPair pair;
    Check(pair.Push(Frame(1, 0)) == AfrPair::Result::Pending, "first L is pending");
    Check(pair.Push(changed) == AfrPair::Result::Invalid, message);
    Check(!pair.Pending() && pair.NextEye() == 0, "invalid pair re-primes from L");
}
}  // namespace

int main() {
    AfrPair pair;
    int submitted = 0;
    for (std::uint64_t source = 1; source <= 201; ++source) {
        const int eye = pair.NextEye();
        const PairEye frame = Frame(source, eye);
        const auto result = pair.Push(frame);
        if (result == AfrPair::Result::Complete) {
            ++submitted;
            Check(pair.Eyes()[0].source == source - 1 && pair.Eyes()[1].source == source,
                  "both submitted eyes are fresh");
            Check(pair.Eyes()[0].pose.position.x == static_cast<float>(source - 1) &&
                      pair.Eyes()[1].pose.position.x == static_cast<float>(source),
                  "each pose matches its source pixels");
            Check(SameFov(pair.Eyes()[0].fov, Frame(source - 1, 0).fov) &&
                      SameFov(pair.Eyes()[1].fov, Frame(source, 1).fov),
                  "per-eye FOV retained");
        }
        Check(result != AfrPair::Result::Invalid, "valid sequence accepted");
    }
    Check(submitted == 100 && pair.Pending(), "201 sources produce 100 pairs and pending L");
    Check(pair.Push(Frame(202, 1)) == AfrPair::Result::Complete,
          "202nd source produces the 101st complete pair");
    Check(pair.Push(Frame(205, 0)) == AfrPair::Result::Invalid, "gap between complete pairs rejected");

    RejectChange(Frame(2, 0), "repeated L rejected");
    RejectChange(Frame(2, 2), "invalid eye rejected");
    RejectChange(Frame(2, -1), "negative eye rejected");
    RejectChange(Frame(3, 1), "gap inside pair rejected");
    RejectChange(Frame(1, 1), "repeated source rejected");
    auto changed = Frame(2, 1);
    ++changed.geometry.generation;
    RejectChange(changed, "recenter/session generation invalidates pair");
    changed = Frame(2, 1);
    ++changed.geometry.width;
    RejectChange(changed, "resize invalidates pair");
    changed = Frame(2, 1);
    ++changed.geometry.format;
    RejectChange(changed, "format change invalidates pair");
    changed = Frame(2, 1);
    changed.geometry.tanHorizontal *= 0.8f;
    RejectChange(changed, "frustum change invalidates pair");
    changed = Frame(2, 1);
    changed.fov.angleLeft += 0.01f;
    RejectChange(changed, "eye FOV change invalidates pair");
    changed = Frame(2, 1);
    changed.geometry.seat[2] = 0.1f;
    RejectChange(changed, "seat change invalidates pair");
    changed = Frame(2, 1);
    changed.geometry.worldScale = 2.0f;
    RejectChange(changed, "world-scale change invalidates pair");
    changed = Frame(2, 1);
    changed.geometry.tanVertical = std::numeric_limits<float>::quiet_NaN();
    RejectChange(changed, "invalid frustum rejected");
    pair.Reset();
    Check(pair.Push(Frame(3, 1)) == AfrPair::Result::Invalid, "R without L rejected");
    Check(pair.Push(Frame(4, 0)) == AfrPair::Result::Pending, "re-prime permits new source ID");
    pair.Reset();
    Check(pair.Push(Frame(5, 0)) == AfrPair::Result::Pending, "explicit cancel clears half pair");
    Check(pair.Push(Frame(6, 1)) == AfrPair::Result::Complete, "fresh pair after cancel");

    std::printf("%s\n", failures == 0 ? "all AFR pair tests passed" : "AFR pair tests failed");
    return failures == 0 ? 0 : 1;
}
