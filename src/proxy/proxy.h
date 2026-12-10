#pragma once

#include <windows.h>

namespace fmvr::proxy {

// Loads (once, thread-safely) the genuine %SystemRoot%\System32\dxgi.dll.
// Always by absolute path: a bare LoadLibrary("dxgi.dll") would find this DLL
// again and recurse.
HMODULE RealModule();

// GetProcAddress against the real dxgi.dll; nullptr if missing.
FARPROC RealProc(const char* name);

// The real factory constructors, for the mod's own use (hook probes). Calling
// these never goes back through the proxy's exports.
HRESULT RealCreateDXGIFactory1(REFIID riid, void** factory);
HRESULT RealCreateDXGIFactory2(UINT flags, REFIID riid, void** factory);

}  // namespace fmvr::proxy
