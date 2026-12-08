#pragma once
#include <cstdarg>
#include <cstdint>

namespace ddc {

// Opens _windows/win64/ddcoop.log next to the game executable.
void LogOpen(const char* tag);
void LogClose();
void Logf(const char* fmt, ...);
void LogHex(const char* label, const void* data, size_t len);

// [log] window=1: mirror every log line, live, into a console window titled with
// the log's path, coloured by what the line says (red: critical, yellow: a
// warning, white: normal, grey: developer detail). Hex dumps stay file-only.
void LogSetConsole(bool on);
// The game's window exists: the log window (if wanted) may open now, after it.
void LogGameWindowReady();

// The developer's half of the log: every battle state, per-frame probes, hex
// dumps. Off unless [diag] verbose=1, because a single fight wrote hundreds of
// thousands of lines and buried the handful that say what went wrong. Anything
// a player or a bug report needs stays on Logf.
void LogSetVerbose(bool on);
bool LogVerbose();
void LogV(const char* fmt, ...);

} // namespace ddc
