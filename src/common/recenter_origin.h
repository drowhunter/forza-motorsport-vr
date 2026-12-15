#pragma once

#include <string>

namespace fmvr {

inline constexpr wchar_t kRecenterOriginFile[] = L"forzavr_origin.ini";

struct RecenterOrigin {
    float rotationY = 0.0f;
    float rotationW = 1.0f;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

bool LoadRecenterOrigin(const std::wstring& path, RecenterOrigin* origin);
bool SaveRecenterOrigin(const std::wstring& path, const RecenterOrigin& origin);

}  // namespace fmvr
