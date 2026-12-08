#pragma once
#include <windows.h>

namespace ddc {

// Redirects one imported function by rewriting its IAT thunk.
//
// The mod's DllMain-time hooks all use this rather than MinHook: it is one
// VirtualProtect and a pointer write, which is safe under the loader lock,
// where allocating trampolines and suspending threads would not be.
//
// Returns the previous target -- call it to chain to the real function -- or
// null if the module does not import that function.
void* PatchIat(HMODULE module, const char* dll, const char* func, void* replacement);

// The same, against the running executable.
void* PatchExeIat(const char* dll, const char* func, void* replacement);

} // namespace ddc
