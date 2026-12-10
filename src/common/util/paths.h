#pragma once

#include <windows.h>
#include <string>

namespace fmvr {

// Recorded in DllMain so everything else can locate files next to us.
void SetSelfModule(HMODULE module);
HMODULE SelfModule();

// Directory containing this DLL (i.e. the game directory), with trailing slash.
const std::wstring& ModuleDirectory();

// ModuleDirectory() + filename.
std::wstring ModuleFile(const wchar_t* filename);

// Full path to a DLL in the real system directory. Used by the proxy to load
// the genuine d3d12.dll rather than recursively loading itself.
std::wstring SystemDllPath(const wchar_t* dllName);

// Base name of the running executable, e.g. "GridLegends.exe".
std::wstring ProcessName();

}  // namespace fmvr
