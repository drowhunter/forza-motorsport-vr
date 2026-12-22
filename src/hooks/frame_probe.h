#pragma once

struct ID3D12CommandQueue;

namespace fmvr::frameprobe {

// Diagnostics for a frame rate held below the headset's. Only with log = 1.

// From the present thread, right before the real Present: marks the game's
// queue, so the log can say how far the GPU was behind (a monitor that holds
// a backbuffer, or real GPU load, shows here; a CPU-side limiter does not).
void MarkFrame(ID3D12CommandQueue* queue);

// From the present thread with every timing line. Logs the GPU line, and when
// the game stays well below the headset's rate for three lines in a row,
// samples where the present thread, the game's frame thread (the one that
// calls slReflexSleep) and the main thread are for about three seconds. Two
// rounds a session at most.
void OnTimingLine(double fps, double runtimePeriodMs);

// From DllMain: remembers the process's first thread.
void Install();

}  // namespace fmvr::frameprobe
