#include <cstdio>
#include <stdexcept>

#include "ui/center_gesture.h"
#include "vr12_settings.h"

void Require(bool condition) {
    if (!condition) throw std::runtime_error("Center gesture regression failed");
}

int main() {
    using fmvr::ui12::CenterGesture;
    CenterGesture key;
    Require(!key.Update(36, true, 0, true).capture);
    Require(!key.Update(36, false, 100, true).recenter);
    Require(!key.Update(36, true, 1000, true).recenter);
    Require(!key.Update(36, true, 1999, true).capture);
    Require(key.Update(36, true, 2000, true).capture);
    Require(!key.Update(36, true, 2500, true).capture);
    Require(key.Update(36, false, 3000, true).recenter);
    key.Update(36, true, 4000, true);
    Require(key.Update(36, false, 4100, true).recenter);
    key.Update(36, true, 5000, true);
    key.Update(82, true, 6000, true);
    Require(!key.Update(82, false, 7000, true).recenter);
    key.Update(82, true, 8000, false);
    Require(!key.Update(82, false, 9000, true).recenter);
    CenterGesture pad;
    pad.Update(1, false, 0, true);
    pad.Update(1, true, 100, true);
    pad.Update(1, true, 200, true, true);
    Require(!pad.Update(1, false, 300, true).recenter);
    pad.Update(1, true, 400, true);
    pad.Update(1, false, 500, false);
    Require(!pad.Update(1, true, 600, true).capture);
    Require(!pad.Update(1, true, 1600, true).capture);
    Require(!pad.Update(1, false, 1700, true).recenter);
    pad.Update(1, true, 1800, true);
    Require(pad.Update(1, true, 2800, true).capture);
    Require(pad.Update(1, false, 2900, true).recenter);
    Require(!fmvr::vr12::Settings{}.padHoldTogglesHud.load());
    std::puts("PASS: release, exact one-second hold, one-shot capture, rebind, combo, disconnect, HUD default");
}
