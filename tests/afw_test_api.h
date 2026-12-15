#pragma once
#include "openxr/afw_plugin_abi.h"

struct AfwTestFrame {
    fmvr::afwabi::FrameWarpEvaluateParams params;
    fmvr::afwabi::CameraData camera;
    fmvr::afwabi::FrameBufferDesc inputs;
    unsigned calls = 0;
};
using AfwTestGetFrame = const AfwTestFrame*(__cdecl*)();
