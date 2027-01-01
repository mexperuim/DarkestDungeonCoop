// load_memory.h -- what the game remembers of the heroes and its own save leaves out.
#pragma once

namespace ddc {
struct LoadMemoryMsg;
// Host: the engine has just put this fight into the save.
void LoadMemoryOnSave();
// Host, with every save it sends.
void LoadMemoryWithSave();
void OnPeerLoadMemory(const LoadMemoryMsg& m);
// The first frame of a fight, and every step after it (before the engine runs the step).
void LoadMemoryOnFightBegins();
void LoadMemoryOnFightStep();
} // namespace ddc
