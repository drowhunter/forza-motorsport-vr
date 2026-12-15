// Export forwarding for the proxy dxgi.dll.
//
// Forza Motorsport imports CreateDXGIFactory1 and CreateDXGIFactory2 from
// dxgi.dll by name (vrmod.py recon). A dxgi.dll in the game folder is loaded
// in place of System32's: the earlier ForzaMotorsportVR attempt and ReShade
// both used this route in this game. The factories are passed straight
// through -- the mod hooks the real factory's vtable (hooks/dx12_hooks.cpp),
// so it also sees factories created by Streamline (sl.interposer.dll), which
// loads the real DXGI by itself.

#include "proxy/proxy.h"

#include <dxgi1_6.h>

#include <mutex>

#include "common/util/log.h"
#include "common/util/paths.h"

namespace fmvr::proxy {
namespace {

HMODULE g_realModule = nullptr;
std::once_flag g_loadOnce;

void LoadRealModule() {
    const std::wstring path = SystemDllPath(L"dxgi.dll");
    g_realModule = ::LoadLibraryW(path.c_str());
    if (g_realModule == nullptr) {
        wchar_t message[512];
        ::_snwprintf_s(message, _TRUNCATE,
                       L"ForzaMotorsportVR could not load the real DXGI runtime:\n%s\n\n"
                       L"Error %lu.",
                       path.c_str(), ::GetLastError());
        ::MessageBoxW(nullptr, message, L"ForzaMotorsportVR", MB_ICONERROR | MB_OK);
    }
}

template <typename Fn>
Fn Real(const char* name) {
    return reinterpret_cast<Fn>(RealProc(name));
}

}  // namespace

HMODULE RealModule() {
    std::call_once(g_loadOnce, LoadRealModule);
    return g_realModule;
}

FARPROC RealProc(const char* name) {
    HMODULE module = RealModule();
    if (module == nullptr) {
        return nullptr;
    }
    FARPROC proc = ::GetProcAddress(module, name);
    if (proc == nullptr) {
        GVR_ERROR("real dxgi.dll has no export '%s'", name);
    }
    return proc;
}

HRESULT RealCreateDXGIFactory1(REFIID riid, void** factory) {
    using Fn = HRESULT(WINAPI*)(REFIID, void**);
    static const Fn real = Real<Fn>("CreateDXGIFactory1");
    return real != nullptr ? real(riid, factory) : E_FAIL;
}

HRESULT RealCreateDXGIFactory2(UINT flags, REFIID riid, void** factory) {
    using Fn = HRESULT(WINAPI*)(UINT, REFIID, void**);
    static const Fn real = Real<Fn>("CreateDXGIFactory2");
    return real != nullptr ? real(flags, riid, factory) : E_FAIL;
}

}  // namespace fmvr::proxy

using namespace fmvr;

extern "C" {

HRESULT WINAPI CreateDXGIFactory(REFIID riid, void** factory) {
    using Fn = HRESULT(WINAPI*)(REFIID, void**);
    static const Fn real = reinterpret_cast<Fn>(proxy::RealProc("CreateDXGIFactory"));
    return real != nullptr ? real(riid, factory) : E_FAIL;
}

HRESULT WINAPI CreateDXGIFactory1(REFIID riid, void** factory) {
    return proxy::RealCreateDXGIFactory1(riid, factory);
}

HRESULT WINAPI CreateDXGIFactory2(UINT flags, REFIID riid, void** factory) {
    return proxy::RealCreateDXGIFactory2(flags, riid, factory);
}

HRESULT WINAPI DXGIGetDebugInterface1(UINT flags, REFIID riid, void** debug) {
    using Fn = HRESULT(WINAPI*)(UINT, REFIID, void**);
    static const Fn real = reinterpret_cast<Fn>(proxy::RealProc("DXGIGetDebugInterface1"));
    return real != nullptr ? real(flags, riid, debug) : E_NOINTERFACE;
}

HRESULT WINAPI DXGIDeclareAdapterRemovalSupport() {
    using Fn = HRESULT(WINAPI*)();
    static const Fn real =
        reinterpret_cast<Fn>(proxy::RealProc("DXGIDeclareAdapterRemovalSupport"));
    return real != nullptr ? real() : S_OK;
}

// ---------------------------------------------------------------------------
// Undocumented exports: forwarded by the thunks in proxy_forward.asm, which
// call back here once per export to find the real function.
// ---------------------------------------------------------------------------

namespace {

// Same order as the FORWARD list in proxy_forward.asm.
const char* const kForwardedExports[] = {
    "ApplyCompatResolutionQuirking",
    "CompatString",
    "CompatValue",
    "DXGIDumpJournal",
    "PIXBeginCapture",
    "PIXEndCapture",
    "PIXGetCaptureState",
    "SetAppCompatStringPointer",
    "UpdateHMDEmulationStatus",
    "DXGID3D10CreateDevice",
    "DXGID3D10CreateLayeredDevice",
    "DXGID3D10GetLayeredDeviceSize",
    "DXGID3D10RegisterLayers",
    "DXGIDisableVBlankVirtualization",
    "DXGIReportAdapterConfiguration",
};

// Stands in for an export the real DLL turns out not to have. Every argument
// is passed in registers or caller-cleaned stack on x64, so one body is safe
// for any signature.
HRESULT MissingExport() {
    return E_NOTIMPL;
}

}  // namespace

void* g_proxyForwardTargets[ARRAYSIZE(kForwardedExports)] = {};

void* ProxyForwardResolve(unsigned index) {
    const char* name = kForwardedExports[index];
    FARPROC proc = nullptr;
    if (HMODULE module = proxy::RealModule()) {
        proc = ::GetProcAddress(module, name);
    }
    if (proc == nullptr) {
        GVR_ERROR("real dxgi.dll has no export '%s'", name);
        proc = reinterpret_cast<FARPROC>(&MissingExport);
    }
    g_proxyForwardTargets[index] = reinterpret_cast<void*>(proc);
    return g_proxyForwardTargets[index];
}

}  // extern "C"
