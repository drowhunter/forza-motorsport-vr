#include "common/recenter_origin.h"

#include <windows.h>

#include <cerrno>
#include <cmath>
#include <cstdio>

#include "common/util/log.h"

namespace fmvr {
namespace {

bool Valid(const RecenterOrigin& origin) {
    const float norm = origin.rotationY * origin.rotationY + origin.rotationW * origin.rotationW;
    return std::isfinite(norm) && std::abs(norm - 1.0f) < 0.001f &&
           std::isfinite(origin.x) && std::isfinite(origin.y) && std::isfinite(origin.z);
}

}  // namespace

bool LoadRecenterOrigin(const std::wstring& path, RecenterOrigin* origin) {
    FILE* file = nullptr;
    const errno_t error = _wfopen_s(&file, path.c_str(), L"r");
    if (error != 0 || file == nullptr) {
        if (error != ENOENT) GVR_WARN("recenter: could not read saved origin (error %d)", error);
        return false;
    }
    RecenterOrigin loaded;
    const int fields = fscanf_s(file, "origin_v1 %f %f %f %f %f",
                                &loaded.rotationY, &loaded.rotationW,
                                &loaded.x, &loaded.y, &loaded.z);
    const bool readFailed = std::ferror(file) != 0;
    const bool closeFailed = std::fclose(file) != 0;
    if (fields != 5 || readFailed || closeFailed || !Valid(loaded)) {
        GVR_WARN("recenter: saved origin is invalid; using the runtime origin");
        return false;
    }
    const float norm = std::sqrt(loaded.rotationY * loaded.rotationY +
                                 loaded.rotationW * loaded.rotationW);
    loaded.rotationY /= norm;
    loaded.rotationW /= norm;
    *origin = loaded;
    GVR_INFO("recenter: restored saved position and heading");
    return true;
}

bool SaveRecenterOrigin(const std::wstring& path, const RecenterOrigin& origin) {
    if (!Valid(origin)) {
        GVR_WARN("recenter: refusing to save an invalid origin");
        return false;
    }
    const std::wstring temporary = path + L".tmp";
    FILE* file = nullptr;
    if (_wfopen_s(&file, temporary.c_str(), L"w") != 0 || file == nullptr) {
        GVR_WARN("recenter: could not open saved origin for writing");
        return false;
    }
    const bool written = std::fprintf(file, "origin_v1 %.9g %.9g %.9g %.9g %.9g\n",
                                      origin.rotationY, origin.rotationW,
                                      origin.x, origin.y, origin.z) > 0;
    const bool closeFailed = std::fclose(file) != 0;
    if (!written || closeFailed ||
        !::MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING |
                                                       MOVEFILE_WRITE_THROUGH)) {
        GVR_WARN("recenter: could not persist position and heading");
        ::DeleteFileW(temporary.c_str());
        return false;
    }
    return true;
}

}  // namespace fmvr
