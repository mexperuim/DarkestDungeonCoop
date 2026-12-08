#pragma once

namespace ddc {

class Resolver;

// Clear the hero's character panel off the guest's screen.
//
// The guest commands monsters; the bottom-left panel is a hero sheet, and it
// sits exactly where the monster panel belongs. This hides it on the guest only,
// and only while it is actually following a host.
//
// It hides, it does not retarget. That panel is typed on Hero* throughout, so
// feeding it a monster would be type confusion inside the renderer -- see the
// note at the top of the .cpp, and the arity rule that decides which of its
// functions may safely be hooked at all.
//
// Reversible with [net] guest_hide_hero_ui=0.
bool InstallGuestUi(const Resolver& res, int hide_hero_ui, int panel_mask);

// How many hero-panel draws were skipped. Zero while connected as a guest means
// the hook is watching the wrong function.
unsigned long GuestUiHidden();

} // namespace ddc
