#pragma once

#include <algorithm>

namespace fmvr::ui12 {

struct DesktopWindowSize {
    int width;
    int height;
};

inline DesktopWindowSize FitDesktopWindow(unsigned renderWidth, unsigned renderHeight,
                                         int preferredWidth, int availableWidth,
                                         int availableHeight) {
    if (renderWidth == 0 || renderHeight == 0 || preferredWidth <= 0 ||
        availableWidth <= 0 || availableHeight <= 0) {
        return {0, 0};
    }
    long long width = std::min({static_cast<long long>(renderWidth),
                                static_cast<long long>(preferredWidth),
                                static_cast<long long>(availableWidth)});
    long long height = width * renderHeight / renderWidth;
    if (height > availableHeight) {
        height = availableHeight;
        width = height * renderWidth / renderHeight;
    }
    return {static_cast<int>(std::max(1LL, width)),
            static_cast<int>(std::max(1LL, height))};
}

}  // namespace fmvr::ui12
