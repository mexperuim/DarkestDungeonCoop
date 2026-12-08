#pragma once

namespace ddc {

// Logs the faulting address (as a Darkest.exe RVA), the dereferenced pointer
// and the integer registers for any hardware exception, then lets the normal
// handler chain proceed unchanged.
// test_crash ([diag], developer only): 1 = an access violation, 2 = a stack
// overflow, on the game thread 300 frames in (CrashTestFrame, from the frame
// hook: the menu draws frames but runs no engine update) -- proof the catcher
// catches.
void InstallCrashInfo(int test_crash = 0);
void CrashTestFrame();

// From the game's own thread, once (the first frame): room on its stack for the
// reporter, and the filter that writes a crash dump.
void CrashInfoOnGameThread();

// What the game thread is doing, kept in ddcoop-lastrun.txt (a mapped file, so it
// survives the process being killed). The next start says where a session that
// never closed was. Pass string literals: the pointer is compared, not the text.
void CrashStep(const char* step);

// The game is closing normally.
void CrashInfoCleanExit();

} // namespace ddc
