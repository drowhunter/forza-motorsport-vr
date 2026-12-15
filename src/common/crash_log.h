#pragma once

namespace fmvr::crashlog {

// Diagnostic: a last-in-chain vectored exception handler that logs serious
// exceptions (access violations, stack overruns, fail-fast, ...) with the
// module and offset they happened at, up to a fixed budget. It never handles
// anything; the game's own handlers still run. Tells a crash apart from a
// deliberate exit when the game dies without a dump.
void Install();

// Logs that the process is going away, and how (from DLL_PROCESS_DETACH).
void NoteProcessDetach(bool processTerminating);

}  // namespace fmvr::crashlog
