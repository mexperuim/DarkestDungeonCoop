#pragma once

namespace ddc {

// Lets a second Darkest.exe run, by making FindWindow report "no such window"
// so the single-instance check never sees the first instance.
//
// MUST be called from DllMain, before the game's entry point runs -- the check
// happens during startup. It is an IAT patch precisely because that is safe
// under the loader lock, where MinHook would not be.
//
// Only acts when the environment variable DD_COOP_ROLE is "guest", so a normal
// single-player session and the host process are both untouched.
void InstallInstanceBypassIfGuest();

bool InstanceBypassActive();
int InstanceBypassBlocked();

} // namespace ddc
