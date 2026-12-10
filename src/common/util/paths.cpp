#include "common/util/paths.h"

namespace fmvr {
namespace {

HMODULE g_self = nullptr;

std::wstring ComputeModuleDirectory() {
    wchar_t buffer[MAX_PATH] = {};
    const DWORD length = ::GetModuleFileNameW(g_self, buffer, MAX_PATH);
    if (length == 0 || length == MAX_PATH) {
        return L".\\";
    }
    std::wstring path(buffer, length);
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L".\\" : path.substr(0, slash + 1);
}

}  // namespace

void SetSelfModule(HMODULE module) {
    g_self = module;
}

HMODULE SelfModule() {
    return g_self;
}

const std::wstring& ModuleDirectory() {
    // Computed once; the DLL does not move while the process lives.
    static const std::wstring directory = ComputeModuleDirectory();
    return directory;
}

std::wstring ModuleFile(const wchar_t* filename) {
    return ModuleDirectory() + filename;
}

std::wstring SystemDllPath(const wchar_t* dllName) {
    wchar_t buffer[MAX_PATH] = {};
    const UINT length = ::GetSystemDirectoryW(buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return dllName;
    }
    std::wstring path(buffer, length);
    path += L'\\';
    path += dllName;
    return path;
}

std::wstring ProcessName() {
    wchar_t buffer[MAX_PATH] = {};
    const DWORD length = ::GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (length == 0) {
        return L"<unknown>";
    }
    std::wstring path(buffer, length);
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

}  // namespace fmvr
