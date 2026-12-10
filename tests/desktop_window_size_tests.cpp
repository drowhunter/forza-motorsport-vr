#include <cstdio>
#include <stdexcept>

#include "ui/desktop_window_size.h"

void Require(bool condition) {
    if (!condition) throw std::runtime_error("Desktop window sizing regression failed");
}

int main() {
    using fmvr::ui12::FitDesktopWindow;
    auto size = FitDesktopWindow(2880, 2880, 1280, 1824, 921);
    Require(size.width == 921 && size.height == 921);
    size = FitDesktopWindow(2880, 2880, 1280, 2400, 1400);
    Require(size.width == 1280 && size.height == 1280);
    size = FitDesktopWindow(3840, 2160, 1280, 1800, 900);
    Require(size.width == 1280 && size.height == 720);
    size = FitDesktopWindow(2160, 3840, 1280, 1800, 900);
    Require(size.width == 506 && size.height == 900);
    size = FitDesktopWindow(2880, 2880, 1280, 600, 900);
    Require(size.width == 600 && size.height == 600);
    size = FitDesktopWindow(640, 480, 1280, 1800, 900);
    Require(size.width == 640 && size.height == 480);
    Require(FitDesktopWindow(0, 2880, 1280, 1800, 900).width == 0);
    Require(FitDesktopWindow(2880, 2880, 0, 1800, 900).width == 0);
    Require(FitDesktopWindow(2880, 2880, 1280, -1, 900).width == 0);
    std::puts("Desktop window sizing regressions passed");
}
