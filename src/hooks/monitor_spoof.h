#pragma once

namespace fmvr::hooks12 {

// Reports the headset's render size as the monitor's size to the game's
// executable (GetMonitorInfoW, EnumDisplaySettingsW current mode,
// GetSystemMetrics screen size), once the render size is known. Call at
// start-up, before the game's code runs.
void InstallMonitorSpoof();

}  // namespace fmvr::hooks12
