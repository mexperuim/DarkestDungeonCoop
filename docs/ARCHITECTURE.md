# Architecture

Looking for the file behind something? [WHERE-TO-LOOK.md](WHERE-TO-LOOK.md).

## Loading

`Darkest.exe` imports one function from `dbghelp.dll` (`MiniDumpWriteDump`), dbghelp is not a
KnownDLL, and Windows searches the application folder first. The mod is a `dbghelp.dll` placed next
to the game: it forwards that function to the real system DLL and installs itself — no injector, no
patched game files.

- **`DllMain`** (loader lock held, so only import-table patches, `iat.cpp`): `CheckGameBuild`
  (fingerprint of `Darkest.exe`; on an unknown build the mod only shows a message), auto-host
  bootstrap, the save-folder redirect, storage mode, the single-instance bypass for a second game,
  the window label. Then it starts **`InitThread`**.
- **`InitThread`** installs everything else, in this order: log + crash info → RTTI index → network
  (password, Steam link, `NetStart`) → dice (`rng_probe`, `initiative_sync`, `resolve_sync`) →
  `battle_probe` → overlay, screenshot, remote input → hero-UI guard, then player-controlled monsters →
  save isolation/storage → sync modules (save transfer, movement, tile fight, brain cooldowns,
  trinkets, items, effects, waves) → barrier, resync → probes and UI data (game state, retreat, camp,
  Hamlet mirror, drag watch, monster view, art, seats) → guest-only parts (monster control, tooltip,
  guest UI) → join, hover, input gate → **`InstallFrameHook` last**.
- **The frame hook** (`frame_hook.cpp`, on `Darkest::UpdateLogicInternal`) is the heartbeat: every
  frame it runs `NetPoll` and then every module's `Poll*` on the game thread. Network handlers only
  store what arrived; the `Poll*` functions apply it, in the frame, where the engine expects writes.

## Finding things in the game

No hardcoded addresses where it can be avoided: `resolve.cpp` finds functions from unique log/assert
strings (string → referencing code → function start), `rtti.cpp` builds class name → vtable from the
game's RTTI at runtime. What cannot be found that way is an rva or struct offset in `dd_offsets.h`, the only file
where they are allowed (the build checks it; [GAME-UPDATE.md](GAME-UPDATE.md) says how they are carried over).
Hooks are MinHook detours (or import-table patches for SDL/Win32 calls).

## Roles and players

One **host** and up to seven **guests**. The host owns the campaign and drives everything outside
fights; guests follow it and act only with their own units: in fights, and outside them by asking the
host (camping skills, curios, scouted traps, items). `seats.cpp` puts each
player on **Heroes / Monsters / Spectators** and decides which player commands which unit;
`controller.cpp` turns that into Local / Remote / AI per actor for the current fight.

## Networking

`net.cpp` is its own TCP transport (up to 8 seats, framing, a version handshake, host relay).
`net_auth.cpp` adds the session password (HMAC challenge) and an encrypted link. `steam_link.cpp`
carries the same TCP stream over Steam P2P (Valve's relay) through localhost bridges — that is how
Steam invites work with no port forwarding.

Messages: `enum class MsgType` in `net.h`, each with a direction comment; payloads are packed structs
behind a 4-byte header `{type, version, length}`. `kProtocolVersion` must match exactly — a different
protocol is refused with a message. On the host, guest-originated messages others need (`Action`,
`RankMove`, `Cursor`) are relayed. `Handle()` in `net.cpp` is one `switch`: check the length, copy the
payload, call the module's `OnPeer*`.

**Adding a message:** enum value (+ direction comment) → packed `XMsg` struct and `SendX` declaration
in `net.h` → `SendX` in `net.cpp` → a `case` in `Handle()` → `OnPeerX` in the owning module (store;
apply from its `Poll*`) → relay entry if guests need each other's → bump `kProtocolVersion`.

## How games stay in step

The principle: **state, not clicks.** A replayed click is at most a view; beside every replay there is
a state-based check and repair. Nothing is fixed "after N seconds" — the game is turn-based, so stalls
and desyncs are detected from reported state.

**In fights** (`battle_probe`, `action`, `target_probe`, `controller`):
- Every decision — actor guid, skill, targets — is made by the game that commands that unit and sent
  to the others; the receiving games inject it where the engine asks its AI (`Battle::GetMonsterAISelectSkill`)
  and where the monster brain picks a target. `DECISION #n` numbers them identically on every game.
- The dice travel too: the battle seed (`rng_probe`), each round's initiative (`initiative_sync`),
  resolve checks (`resolve_sync`), Farmstead waves (`wave_sync`), monster skill cooldowns inside each
  decision (`brain_cooldowns`), the fight the host stepped into (`tile_fight`).
- Monster guids differ between machines; `guid_map` pairs them.
- After each decision the host sends a snapshot of every actor's rank and HP (`desync.cpp`); a guest
  that differs logs `DESYNC @n`, and FIX DESYNC reloads it from the host's save (`resync`).

**Outside fights**: the guest walks where the host walks (`movement`), steps' curio/trap/hunger
effects are replayed through the engine's own effect queue with the host's dice (`effect_sync`), item
uses, the inventory's totals *and slot layout* (`item_sync`), trinkets, HP and stress
(`trinket_sync`), the campfire (`camp_probe`), retreat (`retreat_probe`), the Hamlet (input mirrored in
1920×1080 layout units, `hamlet_mirror`). Save files stream host → guest (`save_transfer`); the
guest writes nothing until the whole set has arrived. `sync_barrier` holds the host while a guest
reloads.

**Joining**: `join.cpp` takes a guest from the main menu into the host's campaign with no clicks —
receive the save, choose a co-op slot (`coop_slots`, `Documents\Darkest\DDCoop`, never the player's own
slots), load, follow. `mod_check` and `dlc_check` compare Workshop mods and DLC first.

## Player-controlled monsters and UI

`player_monster.cpp` makes a player's monster answer "player-controlled" so the engine waits on its
turn (guarded by `hero_ui_guard.cpp`, which keeps hero-only UI away from it). `monster_control.cpp` takes
the choice — keys or the panel — and queues it; `monster_panel`, `monster_view`, `monster_prompt`,
`monster_tooltip`, `skill_info` and `art` draw the monster command panel with the game's own art.
`overlay.cpp` is the ImGui co-op panel (connection, teams, FIX DESYNC, banners). `input_gate.cpp`
filters SDL input so a player cannot act for units they do not own; `hover_probe.cpp` finds the unit
under the cursor.

## Module index

**Startup & plumbing** — `dllmain` (proxy + install order), `iat` (import-table patches), `resolve`
(string-anchor lookup), `rtti`, `log`, `crashinfo` (crash dumps, faulting rva), `ini_gate` (release
builds ignore developer settings), `game_version`, `frame_hook`, `game_state`, `dd_offsets.h`,
`version.h`, `bug_report` (one-click masked bug report), `mod_check`, `dlc_check`.

**Networking & sessions** — `net`, `net_auth`, `player_key`, `player_places`, `steam_link`, `join`, `seats`, `player_names`,
`sync_barrier`, `resync`, `save_transfer`, `storage_mode`, `coop_slots`, `save_isolation`, `autolaunch`.

**Battle sync** — `battle_probe`, `action`, `target_probe`, `controller`, `guid_map`, `rng_probe`,
`initiative_sync`, `resolve_sync`, `brain_cooldowns`, `tile_fight`, `wave_sync`, `retreat_probe`, `desync`.

**Out-of-fight sync** — `movement`, `item_sync`, `trinket_sync`, `effect_sync`, `camp_probe`,
`hamlet_mirror`, `hamlet_cursors`, `drag_watch`.

**Player monsters & UI** — `player_monster`, `hero_ui_guard`, `monster_control`, `monster_prompt`,
`monster_view`, `monster_panel`, `monster_tooltip`, `skill_info`, `art`, `overlay`, `guest_ui`,
`input_gate`, `window_label`, `hover_probe`.

**Developer / test only** (inert in release builds) — `hero_ai` (scoring hero AI for automated
fights), `remote` (scripted input from a request file), `screenshot`, `assert_skip`,
`instance_bypass` (a second game on one PC).

## Settings

Every `ddcoop.ini` read goes through `ini_gate.cpp`. A release build returns the built-in default for
all of `[diag]`, `[experiment]`, `[probe]` and for every `[net]`/`[coop]` key except the few a player
sets (port, host address, password, teams, window size, player name) — so the defaults in
`dllmain.cpp` are the shipping values. `Build.ps1 -Dev` defines `DDCOOP_DEV`, which passes everything
through and embeds a marker `make_release.py` refuses to package.
