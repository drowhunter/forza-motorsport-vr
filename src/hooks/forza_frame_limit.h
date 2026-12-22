#pragma once

namespace fmvr::forza {

// The game's own frame-rate limiter, skipped while the headset paces the game
// (docs/ENGINE-NOTES.md, "Frame limiter").

// Looks for the limiter; call about once a second, not from the game's
// threads (the code may not be decrypted yet, nor the object made). Does
// nothing once it is found or given up on.
void FindFrameLimiter();

// From the present thread, once per frame.
void SkipFrameLimit();

}  // namespace fmvr::forza
