#include <windows.h>

#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>

#include "common/recenter_origin.h"

void Require(bool value) {
    if (!value) throw std::runtime_error("Recenter origin regression failed");
}

int main() {
    wchar_t directory[MAX_PATH]{};
    wchar_t filename[MAX_PATH]{};
    Require(::GetTempPathW(MAX_PATH, directory) != 0);
    Require(::GetTempFileNameW(directory, L"gvr", 0, filename) != 0);
    const std::wstring path(filename);
    fmvr::RecenterOrigin origin{std::sin(0.7f), std::cos(0.7f), 1.2f, -0.5f, 3.4f};
    Require(fmvr::SaveRecenterOrigin(path, origin));
    fmvr::RecenterOrigin loaded;
    Require(fmvr::LoadRecenterOrigin(path, &loaded));
    Require(std::abs(loaded.rotationY - origin.rotationY) < 0.000001f);
    Require(std::abs(loaded.rotationW - origin.rotationW) < 0.000001f);
    Require(loaded.x == origin.x && loaded.y == origin.y && loaded.z == origin.z);
    origin.x = 2.5f;
    Require(fmvr::SaveRecenterOrigin(path, origin));
    Require(fmvr::LoadRecenterOrigin(path, &loaded) && loaded.x == 2.5f);
    origin.x = std::numeric_limits<float>::quiet_NaN();
    Require(!fmvr::SaveRecenterOrigin(path, origin));
    Require(fmvr::LoadRecenterOrigin(path, &loaded) && loaded.x == 2.5f);
    FILE* file = nullptr;
    Require(_wfopen_s(&file, path.c_str(), L"w") == 0);
    std::fputs("origin_v1 0 0 1 2 3", file);
    std::fclose(file);
    Require(!fmvr::LoadRecenterOrigin(path, &loaded));
    Require(loaded.x == 2.5f);
    Require(::DeleteFileW(path.c_str()) != 0);
    Require(!fmvr::LoadRecenterOrigin(path, &loaded));
    Require(::GetFileAttributesW((path + L".tmp").c_str()) == INVALID_FILE_ATTRIBUTES);
    std::puts("Recenter origin persistence regressions passed");
}
