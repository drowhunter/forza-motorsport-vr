#pragma once

namespace fmvr::dev {

// Development tool: a value hunt from inside the game process (the game exits
// under Cheat Engine and debuggers). Driven by a command file next to the
// DLL, one command per file, results appended to fmvr_hunt.out:
//
//     fmvr_hunt.cmd:
//       scan <float> <tolerance>      every 4-byte-aligned float in writable memory
//       next <float> <tolerance>      keep the candidates that now hold this value
//       list <count>                  candidates with their region and neighbours
//       poke <float> <ms> <first> <last>
//                                     write the value to candidates first..last
//                                     (indices of the current list) in a tight
//                                     loop for ms milliseconds, then restore
//       set <float> <index>           write once, no restore
//       watch <index> <ms>            log every change of the value for ms
//       owner <index>                 polymorphic objects (RTTI) starting up
//                                     to 0x1000 bytes before the candidate
//
// Only active with dev_keys = 1. Call PollHuntCommand once per frame.
void PollHuntCommand();

}  // namespace fmvr::dev
