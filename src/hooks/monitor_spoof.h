#pragma once

struct IDXGIFactory1;

namespace fmvr::hooks12 {

// Reports the headset's render size as the monitor's size to the game's
// executable (GetMonitorInfoW, EnumDisplaySettingsW current mode,
// GetSystemMetrics screen size), once the render size is known. Call at
// start-up, before the game's code runs.
void InstallMonitorSpoof();

// The same for DXGI's description of the display (IDXGIOutput GetDesc,
// GetDesc1 and the display-mode lists; vtable hooks), from a factory.
void HookDxgiOutputs(IDXGIFactory1* factory);

}  // namespace fmvr::hooks12
