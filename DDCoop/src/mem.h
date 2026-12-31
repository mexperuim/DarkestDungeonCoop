#pragma once
#include <windows.h>
#include <cstdint>
#include <cstring>

// READING THE GAME'S MEMORY. The only helpers for it: a pointer that came from the game may
// be stale, and a read that fails must be a "no", never a crash.
//
// Windows is asked whether the address can be read BEFORE it is read. Trying and catching the
// fault works too, but the crash reporter sees every fault first and writes it into the
// player's log as an exception -- and IsBadReadPtr works by faulting. The answer is kept for
// the same clock tick, so reading an object field by field asks once.
//
// Used by nearly every file here; owns no data. Tests: any quick test (tools/qt.py fight).
namespace ddc {

// How many bytes can be read from here to the end of the memory block; 0: none.
inline size_t Readable(const void* p) {
    MEMORY_BASIC_INFORMATION m{};
    if (!p || !VirtualQuery(p, &m, sizeof(m)) || m.State != MEM_COMMIT) return 0;
    if (m.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return 0;
    return reinterpret_cast<uintptr_t>(m.BaseAddress) + m.RegionSize - reinterpret_cast<uintptr_t>(p);
}

inline bool Readable(uintptr_t at, size_t n) {
    if (!at || !n || at + n < at) return false;
    thread_local uintptr_t lo = 0, hi = 0;
    thread_local DWORD tick = 0;
    const DWORD now = GetTickCount();
    if (tick == now && at >= lo && at + n <= hi) return true;
    uintptr_t end = at;
    while (end < at + n) {                       // it may span blocks with different rights
        const size_t got = Readable(reinterpret_cast<const void*>(end));
        if (!got) return false;
        end += got;
    }
    lo = at;
    hi = end;
    tick = now;
    return true;
}

template <typename T>
inline bool SafeRead(uintptr_t at, T* out) {
    if (!Readable(at, sizeof(T))) return false;
    __try {
        *out = *reinterpret_cast<const volatile T*>(at);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline bool SafeCopy(uintptr_t at, void* out, size_t n) {
    if (!Readable(at, n)) return false;
    __try {
        memcpy(out, reinterpret_cast<const void*>(at), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

} // namespace ddc
