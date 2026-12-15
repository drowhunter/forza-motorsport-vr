#pragma once

namespace fmvr::dev {

// Development tool: "what writes / reads / executes this address", done from
// inside the game process with hardware breakpoints and a vectored exception
// handler. No debugger is attached, which matters: both GRID Legends and
// DiRT 4 exit shortly after an external debugger attaches and detaches.
//
// Driven by a command file next to the DLL (written by the vr-mod skill's
// `inwatch` tool):
//
//     vrmod_watch.cmd:   <write|access|exec> <address hex> <length 1|2|4|8> <milliseconds> [reg=hex]
//
// The file is consumed, every thread existing at that moment gets DR0 armed,
// and after the given time the hits are written to vrmod_watch.out: one line
// per distinct instruction with a hit count, the registers of its first hit
// and, for exec, the code pointers found on the stack (the callers). The
// optional `reg=hex` keeps only hits where that register has that value.
//
// For a data breakpoint the reported address is the instruction AFTER the
// access. Threads created while a watch is running are not covered.
//
// Call once per frame from the Present hook; costs one file-attribute query
// every 30 calls when idle.
void PollWatchCommand();

}  // namespace fmvr::dev
