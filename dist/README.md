# Darkest Dungeon Co-op v1.6.0

> Mostly tested as several windows on one PC. See *Known limits* and *If something
> goes wrong* below — logs from every player are the most useful thing you can send.

Up to eight players, one campaign. The **host** owns the campaign: it walks the
party, rests, retreats and runs the Hamlet. Everyone else's game follows the host
everywhere and plays its **own heroes**: in fights, and outside them with camping
skills, curios, scouted traps and items. The host puts each
player on a team:

- **Heroes** — the party is shared out among these players. Everyone starts here.
- **Monsters** — these players command the monsters. With nobody on this team,
  the game plays the monsters as usual.
- **Spectators** — watch.

So co-op against the game, and one player (or two) playing the dungeon against
the others, are the same mod with different teams.

---

## Install (1 minute)

1. Download and unzip `DarkestDungeonCoop`.
2. Copy **`dbghelp.dll`** and **`ddcoop.ini`** into your game's `_windows\win64`
   folder. In Steam: right-click Darkest Dungeon → *Manage* → *Browse local
   files*, then open `_windows` → `win64`.
3. Recommended anyway: back up `Documents\Darkest`.

To uninstall, delete those two files. Nothing else is changed.

**If the mod does not load** (no co-op panel in the top-left corner of the game):

- **Antivirus.** The mod is a `dbghelp.dll` that the game loads from its own
  folder, and some antivirus programs flag DLLs like that or quietly quarantine
  them. If the file has disappeared from `_windows\win64`, restore it from your
  antivirus quarantine and add an exception for that folder.
- **"Blocked" download.** Windows sometimes marks downloaded zips as blocked.
  The game can still load the DLL, but some unzip tools refuse or skip files.
  If in doubt: right-click the downloaded zip → *Properties* → tick *Unblock* →
  *OK*, then unzip again.
- **Game updates.** If Steam updates Darkest Dungeon to a build the mod does not
  know, the mod switches itself off and says so on screen rather than risk your
  campaign. Wait for a mod update.

## Your saves

Co-op campaigns live in their **own folder**, `Documents\Darkest\DDCoop`. While
the mod is installed the game should show only co-op campaigns. The mod is made
to leave your own saves alone, but see the two known problems here. The
Butcher's Circus keeps its normal profile.

**Two known problems in 1.6.0 and earlier** (being fixed for 1.6.1):

- **Your normal campaigns in the list.** When the game starts slowly, the
  campaign list can show your normal Darkest Dungeon campaigns from Steam Cloud
  instead of your co-op ones. Do not open any of them: the game would play and
  save your normal campaign. Close the game and start it again.
- **Join while a campaign is open.** Go back to the main menu before you press
  *Join a game*. If one of your own co-op campaigns is open when you press it,
  what you play after that is not saved in that campaign. If it has happened,
  don't join anyone yet, and make a copy of `Documents\Darkest\DDCoop`.

**What goes where:**

- **To host one of your existing campaigns:** open the mod's **Co-op saves**
  panel → *Import one of your campaigns* → **Import**, then **Restart the game
  now**. Importing *copies* the campaign; the original is untouched. New
  campaigns started while the mod is installed are co-op campaigns already.
- **As a guest:** the campaigns you join are kept in a folder of their own
  (`DDCoop\joined`), apart from the co-op campaigns you host. They never take
  up your nine campaign slots, and a guest cannot touch a campaign you host.
  Joining the same host again reuses its copy; the nine most recent hosts are
  kept. A host's campaign is saved on your PC complete or not at all — if it
  cannot be written, nothing changes and the screen says why.
  To carry a joined campaign on as your own, open *Co-op saves → Import*: it is
  listed there as a *Joined game*.
- **One game per campaign.** If a campaign is already open in another game
  window on the same PC, a second window can look at it but nothing it does is
  saved, and a banner says so. Two games can never write one campaign.
- **Save points** (*Co-op saves → Save points*): name the moment you're in and
  come back to it whenever you like — the start of a dungeon, or a fight worth
  replaying. Loading one puts that campaign back and restarts the game; the
  guests receive it when they rejoin. Overwriting a save point and deleting one
  both ask you to confirm, and the campaign a Load is about to replace is kept
  as "before restore" (three deep), so a wrong Load costs one more Load rather
  than the session.

## Play

Press **Play** in Steam. The mod's panel is folded up at the top left -- click
its title to open it (**F9** shows or hides it). Open **Connection** and pick one:

- **Host a game** — your friends join from their PCs. Press **New code** for a
  password (or type your own — never one you use anywhere else), then **Host a
  game**. Give your friends the code and one of the addresses the panel lists
  (tick **Show** to see them), or invite them through Steam (below). Up to seven
  guests.
- **Join a game** — accept the host's Steam invite, or type the host's address
  and the host's password, then press Join. A wrong password is turned away (the
  panel says so).
- **Splitscreen** — two players on one computer. A second window opens and
  follows you. It keeps its copy of the campaign in its own folder.

Then the host loads any co-op campaign. Each guest's game receives it
automatically and follows. A game that has just pressed Join **restarts itself
once** as the host's campaign arrives — that's normal.

**Your choice lasts for that session only.** Next time you press Play you get an
ordinary single-player game, and you pick Host, Join or Splitscreen again when
you want co-op.

### Teams (host, in the panel under *Teams*)

- Each player's name is a button. **Only the host can press them**: a press
  moves that player to the next team, Heroes → Monsters → Spectators.
- The host itself can only be on Heroes or Spectators. It drives the campaign,
  so it never plays the monsters.
- Heroes are shared out evenly among the Heroes players (two players: two
  each; three: two, one, one; four: one each). Monsters are shared out the same
  way at the start of every fight.
- Next to each unit is its owner. The host can pass any unit to a teammate; a
  player can pass one of their own.
- **Set the teams before the others join.** As soon as you press *Host a game* the
  panel lists the first four places (Host, Player 2, 3, 4), whether anyone is there
  yet or not. Places 5 to 8 appear when someone takes them, and start on Spectators. Put each on the team you want; each player arrives on it. The choice is
  remembered for next time.
- Teams can still be changed later, but **a player who is in a fight moves when
  that fight is over** -- their name shows where they are going. Nothing changes
  hands in the middle of a fight because of a team change.
- A unit passed to a teammate during a fight changes hands after its current turn,
  never during it.
- A player whose units are all dead watches until the next fight.
- In a fight every unit carries its player's number at the left end of its health
  bar: **P1** is the host, **P2-P8** the guests in the order they first joined. Yours
  are green. Monsters the game plays have no number.

### Connecting several PCs

- **Easiest: Steam.** The host presses **Host a game**, then **Invite Steam
  friends** (it opens Steam's invite window -- Shift+Tab). A friend who accepts
  joins straight away: no address, no password to type, no VPN, no router
  settings. The game is started for them if it is not running. Their Steam
  connection goes through Valve's relay network.
  - Steam overlay turned off? Press **Copy invite** and send the text to your
    friend; they copy it and press **Paste invite**. It contains your password,
    so send it only to them.
  - Tick **Steam friends can join from my profile** to let any Steam friend use
    *Join Game* on you in the friends list.
  - To accept an invite, the friend has to be at the main menu.
- **Or [Tailscale](https://tailscale.com)** (free). Everyone installs
  it and joins the same Tailscale network. Guests join the host's Tailscale
  address (`100.x.x.x`). No router settings needed.
- **Or:** the host forwards **TCP port 27351** on their router, and guests
  join the host's public IP.

**The connection needs the host's password and is encrypted.** The password
itself never crosses the network: each game proves it knows it, and every
message after that is sealed (AES-256-GCM), so nobody without the password can
join, read the game or change it. Case, spaces and dashes in the password do not
matter. It is stored in `ddcoop.ini` on your own PC, in plain text, and is
masked in bug reports.

**Sharing logs.** The first time you play together, the game asks whether to share
your co-op log with the players in the session, so one bug report covers everyone.
Nothing is sent before you say yes, and then only to those players' games: not to a
website, and not to us. Passwords, invite codes, IP addresses, Windows and PC names,
Steam ids and e-mail addresses are masked first. The logs are kept next to the game as
`ddcoop-shared-*.log`. Change your mind any time: *Share my
co-op log with the players in this session* in the panel.

**Steam invites** carry a code that lets a friend in while you host. To make old
invites useless, press *New invite code* in the panel, under *Connection*.

**Streaming?** IP addresses are hidden in the panel (tick **Show** next to Host
IP to see them) and in the log window.

## Controls

- **Host:** play normally. Outside fights everything is yours to do.
- **On Heroes (guest):** on your hero's turn, play it as you would in single
  player — skills, moving, passing, and items from the party's inventory on
  that hero. Other players' heroes, walking, doors,
  obstacles, retreating and resting belong to the host.
- **Guests, outside fights, with your own heroes:**
  - *At a campfire:* click your hero, then a camping skill, then who it is for.
  - *Curios:* when the party stands at one, click it, then the hand or (right click)
    an item from the pack. Click your hero first to choose who does it.
  - *Traps you have scouted:* click the trap to have your hero disarm it.
  - *Items:* right-click one in the pack to use it on your selected hero.

  Your game asks the host's game, which does it once for everyone. If it can't be
  done, your hero says why. Loot is still the host's to take. The host can switch
  camping skills, or curios and traps, off in the panel under *Teams*.
- **On Monsters:** when it's one of your monsters' turns, press **1–4** to pick
  a skill, then click a hero (or press 1–4) to pick the target. The panel on
  the left lists your monsters and what each skill can reach.
- **Someone else's turn:** your input is held until their turn is over, however
  long they take. Nothing is ever decided for a player who is thinking.
- **F9** hides the mod's panels (for screenshots and videos). The panel starts folded and
  never opens by itself: click its title to open or fold it.
- **Guest, F10** — "let me click": gives you your input back for the game's own
  screens the follower hold would otherwise swallow (the quest-complete
  "keep adventuring" prompt above all). It stays on until you press F10 again,
  or until the next fight or screen. The Connection panel has the same button.
- **Guest, at the main menu:** while your game is being steered into the host's
  campaign a banner reads *JOINING THE HOST* and your input is held. Loading
  screens are never held — when the game asks you to click to continue, click.
- **WAITING FOR THE OTHER SIDE:** when a player is loading in, **every
  player's game waits** for them — no turn is taken or chosen anywhere until
  they have arrived. If you would rather not wait, **F10** on the host plays on
  without them.
- **FIX DESYNC** (in the Sync panel, any player): that player's game reloads the
  host's save and rejoins. The mod does this by itself when it can prove two
  games have parted; the button is for anything it has not noticed.

## If a player drops out

Everyone else plays on. The host plays their heroes meanwhile, and their
monsters go to another Monsters player (or back to the game). When they
reconnect, the host sends them the campaign as it stands, everyone's game waits
until they are in — in the middle of a fight too, on the turn it had reached —
and **they get their own heroes back**.

Every player keeps their number, team and heroes until they are back, in whatever
order you join, and also when the host's game was closed or crashed. Nobody new is
given the place of a player who is away. If somebody is not coming back, the host
opens the panel, *Teams*, and presses **Free this place** next to their name: the
next new player gets it. When every place is kept, a new player sees **NO FREE
PLACE** until the host frees one.

The game knows a player by the mod's `ddcoop.ini` on their PC. After deleting that
file or moving to another PC, you are a new player to the host.

## Good to know

- **Versions:** every player needs the same DD Co-op version. If they differ,
  the game shows **VERSION MISMATCH** and doesn't connect. The mod only runs on
  the current Steam version of Darkest Dungeon; on any other version it
  switches itself off and says so on screen, without touching your game or
  saves. The panel's title shows your DD Co-op version.
- Co-op campaigns are not synced by Steam Cloud. Your own campaigns keep
  syncing as normal whenever you play without the mod.
- **Mods:** every player needs the same Workshop mods. If anything is missing,
  the guest's panel says **MOD MISMATCH** and names it. Enable mods *before*
  starting a session.
- Recommended: add `-skiptutorial` to the game's Steam launch options.
- **Your turn:** your hero says "Your turn!" and the taskbar flashes when it's
  your turn in a fight (switch either off in the panel, under *Battle*). When the
  mod holds back a click, your hero says why.
- **Updates:** the panel's title says when a newer DD Co-op is out. The mod asks
  GitHub once at start and sends nothing about you; `update_check=0` under
  `[ui]` in `ddcoop.ini` turns it off.
- **To play your own (non-co-op) campaigns**, remove `dbghelp.dll`; put it back
  for co-op. While the mod is installed the game only sees co-op campaigns.

## What works

- Guests join the host's campaign automatically and follow it: entering a
  dungeon, room to room, corridors, returning to the Hamlet. The party now
  **walks** on the guests' screens instead of jumping.
- Fights start for every player at the same moment, in hallways and rooms.
- In battle: every action, target, move and random roll is kept in step; the
  host's numbers win if anything drifts by a point.
- Two to eight players; sharing the heroes; one or two players on the
  monsters; spectating.
- Torchlight, items, HP, stress, afflictions, trinkets, the map, supplies and
  loot follow the host. Curio and trap effects land the same for everyone.
- Camping, retreating (the host's call) and finishing a quest.

## Known limits

- **Play between real PCs has not been tested yet** — everything so far ran as
  several windows on one PC. Please report how it goes.
- **Changing teams by clicking the panel** is new and has had little testing.
- Only tested on a few dungeons; boss fights haven't been played through.
- **Fullscreen:** if you can see the mod's panel but can't click it, switch the
  game to windowed and send us your logs.

## If something goes wrong

Send the `ddcoop*.log` file(s) from `_windows\win64` on each PC, plus a line on
what you saw and roughly when. The logs record what the mod decided and why,
with timestamps. The same log is shown live in the **DD Co-op log** window that
opens with the game (it closes with the game; `window=0` under `[log]` in
`ddcoop.ini` stops it opening).

- **Two screens disagree:** press FIX DESYNC on the one that is wrong.
- **VERSION MISMATCH:** every player needs the same release.
- **MOD MISMATCH:** enable the same Workshop mods on every PC.
- **"This campaign is already open in another game window":** two windows on
  one PC have the same campaign loaded. Close one; nothing was lost.
- **"The host's campaign could not be saved on this PC":** the message gives
  Windows' reason. Most often its ransomware protection blocks the game: in
  *Windows Security → Virus & threat protection → Ransomware protection*, allow
  `Darkest.exe` under *Controlled folder access*. Then join again. Nothing was
  changed.
- **Can't connect:** check the address and port, that the host pressed *Host a
  game*, and (over the internet) Tailscale or the forwarded port. Through Steam:
  both players need Steam running and online, and the host must still be hosting.

See `CHANGELOG.md` for what changed in each version.
