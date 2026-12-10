#include "vr12_game_config.h"

#include "common/util/log.h"
#include "vr12_settings.h"

namespace fmvr::vr12 {

bool ApplyRenderSize(int size) {
    if (size == 0) {
        return true;
    }
    GVR_WARN("game config: render size %d requested, but Forza Motorsport's settings file "
             "is not handled yet -- set the resolution in the game's video options",
             size);
    return false;
}

void ApplyGameConfigAtStartup() {
    LoadSettings();
}

}  // namespace fmvr::vr12
