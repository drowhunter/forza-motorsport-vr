#pragma once

namespace fmvr::hooks12 {

// Makes the game executable's OutputDebugStringA/W do nothing unless a
// debugger is attached. Call at start-up.
void MuteGameDebugOutput();

}  // namespace fmvr::hooks12
