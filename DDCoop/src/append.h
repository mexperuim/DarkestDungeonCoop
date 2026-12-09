#pragma once
// Bounded append for building one line of text piece by piece.
//
//     int w = 0;
//     for (...) w = AppendF(buf, sizeof(buf), w, "%s%d", w ? "," : "", x);
//
// Unlike `w += snprintf(buf + w, cap - w, ...)`, the length never passes cap - 1:
// snprintf returns the length it WANTED to write, so once a line was cut short the
// next call got a pointer past the end and a huge size_t (CodeQL
// cpp/overflowing-snprintf, 2026-12-09). The text is cut, never overrun.
#include <cstdarg>
#include <cstddef>
#include <cstdio>

inline int AppendF(char* buf, size_t cap, int w, const char* fmt, ...) {
    if (cap == 0) return 0;
    if (w < 0) w = 0;
    if (static_cast<size_t>(w) >= cap - 1) return static_cast<int>(cap - 1);
    va_list ap;
    va_start(ap, fmt);
    const int r = vsnprintf(buf + w, cap - static_cast<size_t>(w), fmt, ap);
    va_end(ap);
    if (r < 0) return w;
    const size_t end = static_cast<size_t>(w) + static_cast<size_t>(r);
    return static_cast<int>(end >= cap ? cap - 1 : end);
}
