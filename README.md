<p align="center"><img src="docs/images/title.webp" alt="Darkest Dungeon Co-op" width="720"></p>

<h1 align="center">Darkest Dungeon Together</h1>

<p align="center"><a href="https://github.com/mexperuim/DarkestDungeonCoop/actions/workflows/build.yml"><img src="https://github.com/mexperuim/DarkestDungeonCoop/actions/workflows/build.yml/badge.svg" alt="build"></a> <a href="https://github.com/mexperuim/DarkestDungeonCoop/releases/latest"><img src="https://img.shields.io/github/v/release/mexperuim/DarkestDungeonCoop" alt="release"></a></p>

<p align="center"><i>Ruin has come to our family... and this time, it brought friends.</i></p>

<p align="center">
DD Co-op v1.6.1 — campaign co-op and hero vs monster PvP for Darkest Dungeon 1<br>
<a href="https://www.nexusmods.com/darkestdungeon/mods/2282">Download on Nexus Mods</a> ·
<a href="dist/CHANGELOG.md">Changelog</a> ·
<a href="dist/README.md">Player guide</a> ·
<a href="#for-developers">For developers</a>
</p>

---

## Overview

Darkest Dungeon Together lets **up to eight players** share one campaign. The host runs the Hamlet
and walks the party; everyone else's game follows the host everywhere (into the dungeon, room to
room, through corridors, back to town) and plays in fights.

<p align="center"><img src="docs/images/overview.webp" alt="A fight with a player commanding the monsters" width="720"></p>

The host puts each player on a team:

- **Heroes** — the party is shared out between these players. Everyone starts here, so by default
  this is co-op against the game.
- **Monsters** — these players command the monsters in every fight, bosses included. With nobody on
  this team the game plays the monsters as usual.
- **Spectators** — watch.

So co-op and PvP are the same mod with different teams. Please report any problems
you run into.

## Hero vs Monster PvP

Any player except the host can command the monsters. A monster player has every skill the monster
has, and a monster panel built to look like the hero one: the party on both sides, HP, armor,
resistances, what each skill can reach, and a description of each skill on hover.

<p align="center"><img src="docs/images/monster-panel.webp" alt="The monster command panel" width="720"></p>

If you would rather not use the panel, or want to be quicker: press **1-4** to pick a skill, then
click a hero (or press 1-4) to pick the target. In the example below, the Bone Courtier has two
skills: the first hits ranks 1 and 2, the second the same attack on ranks 3 and 4. Skills that hit
every rank skip the target step.

<p align="center"><img src="docs/images/monster-keys.webp" alt="Picking a monster skill with the keys" width="480"></p>

Guards and heals can be aimed at your own monsters by clicking the ally (or its rank number).
Monsters that cannot be targeted by a skill are greyed out.

## Co-op Campaign

Don't want PvP? Leave everyone on Heroes. The party is split evenly or unevenly between the players
however the host likes, and you fight the dungeon together. A player whose heroes are all dead
watches until the next fight.

<p align="center"><img src="docs/images/coop.webp" alt="Co-op: heroes shared between players" width="720"></p>

## Features

- **2 to 8 players** in one campaign, over a network, through **Steam invites**, or as several
  windows on one PC (Splitscreen).
- **Host-assigned teams**: Heroes, Monsters and Spectators, changeable at any time.
- **Monster UI and full monster combat** for PvP, bosses included.
- **Combat sync**: turn order, dice, damage, hits and misses, deaths and items used are the same on
  every screen.
- **Party sync**: HP, stress, afflictions and virtues, positions and the torch.
- **Dungeon sync**: the explored map, traps, curios, supplies and loot. The party walks on the
  guests' screens.
- **Camping and trinkets**: the campfire, the meal, camping skills, the ambush roll, and trinket
  swaps in town and in the dungeon.
- **Campaign importing**: host a copy of one of your own campaigns.
- **Separate co-op saves**: your single-player saves are never touched.
- **Save points**: name a moment and come back to it, like a checkpoint.
- **Drop-in reconnect**: a dropped player is played around, and gets their own heroes back when they
  return, even mid-fight.
- **No turn timers**: nobody is ever rushed or has a turn decided for them.
- **Workshop mods supported**, as long as every player has the same ones enabled.
- **Encrypted, password-protected connection.**

## Requirements

- Darkest Dungeon 1 on Steam, the current build. On any other version the mod switches itself off
  and says so, without touching your game or saves.
- Windows, 64-bit.
- Every player needs the same mod version and the same Workshop mods. Otherwise the panel shows
  VERSION MISMATCH or MOD MISMATCH and names what differs.

## Installation

1. Download and unzip the mod ([Nexus Mods](https://www.nexusmods.com/darkestdungeon/mods/2282)).
2. Copy `dbghelp.dll` into the game's `_windows\win64` folder (Steam: right-click
   Darkest Dungeon > Manage > Browse local files):
   ```
   steamapps\common\DarkestDungeon\_windows\win64\dbghelp.dll
   ```
3. Start the game. The DD Co-op panel appears folded at the top left; click it to open it (F9 shows
   or hides it). The mod keeps its settings in a `ddcoop.ini` that it makes next to `dbghelp.dll`.

**Updating:** replace `dbghelp.dll` and leave `ddcoop.ini` where it is. Hosts know you by it.

<p align="center"><img src="docs/images/panel.webp" alt="The DD Co-op panel" width="420"></p>

The `README.md` in the download ([`dist/README.md`](dist/README.md)) covers installing, uninstalling
and troubleshooting step by step. Recommended: add `-skiptutorial` to the game's Steam launch options.

## How to Play

**1. The host opens a game.** Open *Connection* in the panel. Press *New code* for a password (or
type your own, never one you use anywhere else), then *Host a game*. Give your friends the code and
your address (tick *Show* to see it) — or press *Invite Steam friends*.

<p align="center"><img src="docs/images/host.webp" alt="Hosting a game" width="420"></p>

**2. Guests join.** Type the host's address and password, then press *Join* — or accept the host's
Steam invite. Joined players show up in the host's panel.

<p align="center"><img src="docs/images/join.webp" alt="Joining a game" width="420"></p>

The screenshots were taken on one PC, so they show 127.0.0.1 (this computer). Over a network, use
the host's real address.

**3. The host sets the teams.** Each player's name in the *Teams* section is a button only the host
can press. Each press moves that player to the next team: Heroes > Monsters > Spectators. The host
itself can only be on Heroes or Spectators, since it drives the campaign. For plain co-op, leave
everyone on Heroes. Teams are best set before players join, and are remembered for next time.

<p align="center"><img src="docs/images/teams.webp" alt="Setting the teams" width="420"></p>

**4. The host loads a campaign.** Co-op campaigns are kept apart from your single-player ones. To
bring one of your own campaigns in: *Co-op saves > Import one of your campaigns*. This copies it;
the original is untouched.

The host's campaign is sent to every guest automatically, so guests need no save of their own. A
guest's game restarts once as the campaign arrives and loads for roughly 15-60 seconds. That is
normal.

<p align="center"><img src="docs/images/campaign-arrives.webp" alt="The campaign arriving on a guest" width="560"></p>

**5. Share out the heroes.** Heroes are shared out evenly between the Heroes players. Next to each
unit is its owner: the host can pass any unit to another player by clicking the owner, and a player
can pass one of their own. In a fight, every unit shows its player's number on its health bar (P1 is
the host, P2 and up the guests); yours are green.

In this example, a new campaign on the Old Road has Reynauld and Dismas, both held by the host:

<p align="center"><img src="docs/images/heroes-1.webp" alt="Both heroes held by the host" width="420"></p>

Clicking Dismas's owner passes him to Player 2, who now plays him. The host no longer can.

<p align="center"><img src="docs/images/heroes-2.webp" alt="Dismas passed to Player 2" width="420"></p>

Moving Player 2 to Monsters (for PvP) takes their heroes away: Dismas goes back to the host, and
Player 2 commands every monster in the fight:

<p align="center"><img src="docs/images/heroes-3.webp" alt="Player 2 moved to Monsters" width="420"></p>

**6. Play.** The host plays normally: walking, doors, resting, retreating, loot and the Hamlet are the
host's. Guests act on their own units in fights, and outside fights use their own heroes' camping skills,
curios, scouted traps and items. While it is someone else's turn your input is
held, however long they take.

## Connecting Over the Internet

- **Easiest: Steam invites.** The host presses *Invite Steam friends*; a friend who accepts joins
  straight away, without typing an address or the password. The connection runs over Valve's relay
  network — no VPN, no port forwarding. With the Steam overlay off, *Copy invite* / *Paste invite*
  does the same through any chat.
- **Or: Tailscale** (free). Everyone joins the same Tailscale network, and guests join the host's
  Tailscale address (100.x.x.x).
- **Or:** the host forwards TCP port 27351 on their router, and guests join the host's public IP.

The connection needs the host's password and is encrypted. Streaming? IP addresses are hidden in the
panel until you tick *Show*.

## Controls

| Key | |
| --- | --- |
| **F9** | show or hide the mod's panels (for screenshots and videos) |
| **F10** (guest) | "let me click": gives you your input back on screens the game would otherwise hold, such as the quest-complete prompt |
| **F10** (host) | play on without a player who is still loading in |
| **1-4** (monster player) | pick a skill, then a target |

## Desyncs

**What is a desync?** Two players' games disagreeing: different HP, a monster doing something
different on each screen, loot that doesn't match. Darkest Dungeon was never built for multiplayer,
so the mod keeps every game in step itself, and occasionally something slips.

**How do I tell?** The mod watches for it. The *Sync* section of the panel turns red and shows a count
when two games have parted. Most of the time the mod repairs it by itself.

**What do I do?** Press *Sync > FIX DESYNC* on the game that is wrong. That game reloads the host's
campaign and rejoins, usually in about fifteen seconds. Disconnecting and reconnecting works too.

Please report the ones you can repeat. "Using a bandage doesn't show up for the other player" is
exactly the kind of report that gets fixed for everyone.

## Your Saves

- Co-op campaigns live in their own folder, `Documents\Darkest\DDCoop`. While the
  mod is on, it never opens or writes your normal campaigns.
- Campaigns you join as a guest are kept apart from the ones you host and don't use your campaign slots.
- While the mod is installed the game shows only co-op campaigns. To play your own campaigns, remove
  `dbghelp.dll`; put it back for co-op.
- Save points (*Co-op saves > Save points*): name the moment you're in and come back to it whenever
  you like.

- After a game update the mod does not know yet, it switches itself off and says so. The list then shows your
  **normal** campaigns, and what you play is saved in them. Your co-op campaigns are safe in the folder above.

**Update if you have 1.6.0 or earlier.** There the list could show your normal campaigns from Steam Cloud after
a slow start, and progress was saved in the wrong folder if you pressed *Join a game* while a campaign of your own
was open. Both are fixed in 1.6.1.

## Uninstalling

Delete `dbghelp.dll` and `ddcoop.ini` from `_windows\win64`. The mod changes no
other game files.

## Known Issues

- Combat desyncs still happen occasionally: if the Sync section shows red, press
  FIX DESYNC.
- Outside fights, guests can use their own heroes' camping skills, curios, scouted traps and items, but most menus
  stay the host's, by design: it keeps their game from drifting from
  the host's. If a guest is stuck on a screen, press F10.
- Manually installed mods only work if every player has them. Workshop mods are checked for you.
- Big overhauls and new-map mods are untested.
- Boss fights have only been lightly tested.
- Fullscreen: if you can see the panel but can't click it, switch the game to windowed and send your logs.
- A Steam update to Darkest Dungeon switches the mod off until the mod is updated to match.

## Reporting a Bug

Post it on the [Nexus page](https://www.nexusmods.com/darkestdungeon/mods/2282) (Posts or Bugs tab)
or open an issue here. Format doesn't matter. What helps most:

- Host, guest, or both?
- Where: Hamlet, in a fight, in a corridor, the menu?
- What went wrong, in a sentence ("bandages don't sync to the guest" is plenty).
- The `ddcoop*.log` file from `_windows\win64` on each PC if you can — or the panel's one-click bug
  report, which masks your IP address, user name, PC name, Steam id and e-mail.

## FAQ

**Can the host play the monsters?** No. The host drives the campaign, so it can be on Heroes or
Spectators only.

**Do guests need their own save?** No. The host's campaign is sent to them when they join.

**My game restarted when I joined. Is that a bug?** No. A guest's game restarts once as the host's
campaign arrives.

**Someone dropped out. Do we have to stop?** No. Everyone plays on and the host plays their heroes.
When they reconnect, every game waits until they are back in, and they get their own heroes back.

**Can we play with different languages?** Yes, since 1.1.3.

## Changelog

**v1.6.1** — plays together with 1.6.0.
- Updating keeps your `ddcoop.ini`, and with it your place: the download has none any more, the mod makes it.
- A hero who breaks down right before a fight has the bonuses and penalties of it in every game.
- The party stops walking when a player who comes back is loading in.
- Everybody waits for the host's word on who is surprised, so a fight cannot come apart at its start.

**v1.6.0** — every player must update; it does not play with 1.5.0, 1.5.1 or 1.5.2.
- Everyone who comes back keeps their player number, team and heroes, also after the host's game restarted.
- Somebody new never takes the place of a player who is away; the host can free a place in the Teams panel.

**v1.5.2** — works with 1.5.0 and 1.5.1; best if everyone updates.
- Joining works on PCs whose Windows user name or Documents folder has letters from another alphabet.
- If a campaign can't be saved, the message gives the real reason. It used to say "disk full" and "missing DLC".
- A friend without the free Butcher's Circus can join.
- Fixed: a guest's hero could get a different affliction outside fights; a guest could leave the dungeon alone.
- Joining is about 8 seconds faster.

**v1.5.1** — works with 1.5.0; the host needs it for these fixes.
- Fixed: over a very slow connection, the host's game could play a guest's hero at the start of a fight.
- Fixed: a player who joined or came back between rooms could miss bonuses the heroes had just got.
- Fixed: a guest's item could end up on a curio the host had open.

**v1.5.0** — every player needs this version.
- Guests take part outside fights with their own heroes: camping skills, curios and scouted traps. The host can
  switch it off.
- Fixed: an item the host used on a curio was also used on the hero in the other players' games.

**v1.4.0** — every player needs this version.
- Fixed: "Save a bug report" in 1.2.1 to 1.3.0 included your Steam invite code. It is masked now, and every
  host gets a new code, so an old one no longer works.
- One bug report can cover every player: the game asks whether to share your co-op log with the players in
  the session. Private details are masked, and it goes nowhere else.

**v1.3.0** — every player needs this version.
- Fixed: guests crashed when the party retreated twice from the same room.
- Fixed: a hero's skills changed during an expedition only changed for the host.
- Fixed: in the Hamlet the other players could run ahead of the host after a click the host's game ignored.
- Your hero says "Your turn!" (and the taskbar flashes); it also says why a click was held back.
- The panel says when a newer version is out.

**v1.2.2** — every player needs this version.
- Fixed: after the host answered an Embark warning ("continue without a full contingent?"), the other
  players stayed a screen behind and could end up with a different party.

**v1.2.1** — every player needs this version.
- Safer connections: the host checks what other players send; Steam invites no longer carry your password.
- Fixed: a hero at Death's Door could live on one screen and die on another at the start of their turn.
- The host's Hamlet waits while the other players load in, so nothing changes before they arrive.

**v1.2.0** — every player needs this version.
- Join through Steam: no VPN, no port forwarding.
- Up to 8 players; anyone after the fourth joins as a Spectator.
- Guests can use items on their own heroes outside fights.
- The co-op panel starts folded and only opens when you click it.
- Fixes: a monster commanded by a player hitting or guarding the wrong unit; the Farmstead splitting
  when a player controls the monsters; The Collector appearing for one player only; Death's Door
  after a trap on the host only; a guest stuck behind an Embark warning; and several crashes.

Full history: [`dist/CHANGELOG.md`](dist/CHANGELOG.md).

---

## For developers

This repository is the mod's full source. Everything below is about how it is built.

### How it works

The mod is a C++ DLL named `dbghelp.dll` placed next to `Darkest.exe`. The game imports one function
from dbghelp and Windows searches the application folder first, so the mod loads with **no injector
and no patched game files**; it forwards that function to the real system DLL. Inside the game it
finds what it needs by string anchors and RTTI class names in this build of the executable, hooks
the engine with [MinHook](https://github.com/TsudaKageyu/minhook), and draws its panels with
[Dear ImGui](https://github.com/ocornut/imgui) over the game's SDL2/OpenGL window.

Games stay in step by **state, not replayed clicks**:

- **In fights**, the game that commands a unit makes the decision (actor, skill, targets) and sends
  it; the others inject it where the engine asks its AI. The dice travel too — the battle seed, each
  round's initiative, resolve checks, Farmstead waves, monster cooldowns — so every game rolls the
  same numbers. After each decision the host sends a snapshot of every unit's rank and HP; a game that
  differs logs `DESYNC` and can reload from the host's save.
- **Outside fights**, the host is the authority: movement, curio and trap effects (through the
  engine's own effect queue, with the host's dice), items and the inventory layout, trinkets, HP and
  stress, the campfire, retreat, and the Hamlet. Save files stream host → guest; a guest writes
  nothing until the whole set has arrived.
- **Networking** is the mod's own TCP transport (up to 8 seats, a version handshake, host relay),
  with a password handshake and an encrypted link, optionally carried over Steam P2P through
  localhost bridges — that is how Steam invites work without port forwarding.

Details: [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md).

### Building

Requires Windows x64 and the **Visual Studio 2022 Build Tools** (MSVC, Windows SDK). Every library
the build needs is vendored in `third_party/`.

```powershell
.\Build.ps1 -Config Release                 # release build -> build\dbghelp.dll
.\Build.ps1 -Config Release -Dev -Install   # developer build, copied into the test installs
python tools\make_release.py                # package a release zip (release builds only)
```

A release build ignores every developer setting; `-Dev` builds listen to the `[diag]` switches the
test harness uses. See [`docs/BUILDING.md`](docs/BUILDING.md) and [`docs/RELEASING.md`](docs/RELEASING.md).

### Testing

Multiplayer is tested on one PC with several game installs playing each other — one command sets
that up ([`docs/DEV-RIG.md`](docs/DEV-RIG.md)). Short single-goal tests run back to back and end the
moment they are decided:

```powershell
python tools\setup_rig.py          # once: clones, developer build, seats, save points
python tools\qt.py --list
python tools\qt.py inv_host monster_pick
python tools\all_tests.py release   # before a release; "quick" needs no game
```

See [`docs/TESTING.md`](docs/TESTING.md).

### Repository layout

```
DDCoop/src/        the mod's C++ source (about 65 modules — see the architecture doc)
DDCoop/ddcoop.ini  the developer settings template
Build.ps1          build script
dist/              what a release ships besides the DLL: player guide, changelog, settings
docs/              developer documentation, and the screenshots on this page
tools/             Python tools: test harness, log checkers, debugging, porting, release packager
scripts/ghidra/    Ghidra scripts and their runners, for reverse engineering
testsaves/         test save points (the starts the tests play from)
third_party/       Dear ImGui, MinHook, SDL2 headers + import lib, stb_image, vswhere
.github/           issue and pull-request templates
```

### Developer documentation

- [`docs/DEV-RIG.md`](docs/DEV-RIG.md) — **setting up a developer rig**: test installs, seats, save points (`tools\setup_rig.py`)
- [`docs/BUILDING.md`](docs/BUILDING.md) — toolchain, developer vs release builds, installing
- [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) — modules, startup order, network protocol, how sync works, adding a message
- [`docs/TESTING.md`](docs/TESTING.md) — test installs, quick tests, log checkers, hang/crash tools
- [`docs/RELEASING.md`](docs/RELEASING.md) — packaging; what may never ship
- [`docs/REVERSE-ENGINEERING.md`](docs/REVERSE-ENGINEERING.md) — finding things in `Darkest.exe`; porting to a game update
- [`tools/README.md`](tools/README.md) — every tool, by purpose

### Contributing

Issues and pull requests are welcome — see [`CONTRIBUTING.md`](CONTRIBUTING.md). Bug reports with
every player's `ddcoop*.log` are the most useful thing you can send.

## Credits

Darkest Dungeon by Red Hook Studios. This is an unofficial, free fan mod, not affiliated with or
endorsed by Red Hook Studios. Built by reverse engineering the game; no game files are modified, and
this repository contains no game files or game code.

Uses [Dear ImGui](https://github.com/ocornut/imgui) (MIT), [MinHook](https://github.com/TsudaKageyu/minhook)
(BSD-2-Clause), [SDL2](https://www.libsdl.org/) headers (zlib) and
[stb_image](https://github.com/nothings/stb) (public domain) — see [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).

## Licence

Free to download, build and play. **Modifying or redistributing it (including re-uploading the mod)
needs permission from the owner, mexperuim** — see [`LICENSE`](LICENSE); ask by opening an issue.
Security problems: [`SECURITY.md`](SECURITY.md).
