#pragma once

namespace ddc {

// Clicks and keys, sent to this game from a script.
//
// The other half of screenshot.cpp. A picture tells the developer what the
// screen looks like; this is what lets them change it -- load a campaign, walk
// into a dungeon, answer a prompt -- without a person sitting at two windows.
//
// Input is POSTED TO THE GAME'S OWN WINDOW rather than typed at the desktop.
// The real cursor never moves, the window never has to be in front, and the
// other install (which is always sitting on top of this one during a test) is
// unaffected. SDL turns those messages into its own events exactly as it does
// for a human, so the game cannot tell the difference and none of its input
// handling is bypassed.
//
// FILE-DRIVEN: write lines into <exe dir>\ddcoop-input.req and
// ddcoop-input.done appears when the last one has been sent.
//
//     move 640 360        put the pointer there
//     click 640 630       move, press, release
//     rclick 200 200      right button
//     key escape          escape, space, return, f1-f12, 0-9, a-z
//     sleep 1500          wait, in milliseconds
//     travel [slot|coXX]  leave this room through an exit, by the engine's own
//                         move (no map click); holds until the party arrives
//     door                what W does at a corridor's end; holds until arrival
//     obstacle            press an obstacle dialog's item button (the shovel)
//
// Unknown lines are logged and skipped, never guessed at.
//
// Developer setting ([diag] remote_input=1). No release enables it: a game that
// takes commands from a file it does not own is not something to ship.
void InstallRemoteInput(int enabled);

// Called once per frame from the swap hook: picks up new command files and
// closes off a finished batch.
void PollRemoteInput();

// Called from the SDL_PollEvent hook. RemoteNextEvent fills the game's own
// event structure with the next scripted click or key and returns true when it
// did; RemoteNoteEvent watches real events go past so a synthetic one can carry
// the same window id.
bool RemoteNextEvent(void* sdl_event);

// The event RemoteNextEvent just filled is the host's Hamlet input replayed here
// (RemoteInjectMirror) -- never this player's, so never for this game's own panel.
bool RemoteLastWasMirror();
// The event RemoteNextEvent last filled is a "gclick": the co-op gate judges it.
bool RemoteLastWasGated();
// ...an "mclick": the host's mirror sends it, this game never sees it (tests only).
bool RemoteLastWasMirrorOnly();
void RemoteNoteEvent(const void* sdl_event);
bool RemoteInputActive();

// A key press the MOD ITSELF sends, whatever [diag] remote_input says -- used by
// the join to dismiss "Press SPACE or CLICK to Continue" for a joining guest.
// Same road as a scripted key (focus first, then down and up). False if the key
// is unknown or a press is already queued.
bool RemoteInjectKey(const char* name);

// The host's Hamlet input replayed on a guest (hamlet_mirror.cpp): a and b are
// window pixels, or (wheel) the wheel's y, or (keys) the key's SDL keycode.
enum MirrorKind {
    kMirrorMove = 1, kMirrorLeftDown, kMirrorLeftUp, kMirrorRightDown,
    kMirrorRightUp, kMirrorWheel, kMirrorKeyDown, kMirrorKeyUp,
    kMirrorDecide   // no input: the host answered its Embark warning (hamlet_mirror.cpp)
};
void RemoteInjectMirror(int kind, int a, int b);

// A marker behind the mirrored input queued so far: fn(arg) runs once every
// input queued before it has been handed to the game and the game has asked for
// input again (a frame later at least) -- so it has acted on all of them.
void RemoteInjectMark(void (*fn)(int), int arg);

// Throws away the host's Hamlet input still queued here (markers stay) and lets
// go of any button or key it holds down. Returns how many steps were dropped.
int RemoteDropMirror();

// Some of the host's Hamlet input is still queued: this game has not acted on
// everything the host sent yet.
bool RemoteMirrorQueued();

// How many of the host's Hamlet input steps have been handed to the game so far.
unsigned long RemoteMirrorDelivered();

} // namespace ddc
