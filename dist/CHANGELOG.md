# DD Co-op changelog

## 1.6.1 (2027-01-01)
**Every player must update: this version does not play together with 1.6.0.**
- **Fixed: progress could be lost by pressing *Join a game* while a campaign of your own was open.** What you
  played after that was saved in the folder for joined games, not in your campaign. Join now waits until you
  are in the main menu, and so does a Steam invite. All versions since 1.2.0 had this.
- **Fixed: on a slow start the list of campaigns could show your normal campaigns from Steam Cloud** instead of
  the co-op ones. Opening one would have played and saved your normal campaign. The mod now keeps that list from
  being made. If it ever comes up all the same, the game tells you and closes before anything can be opened.
  While the mod is on, it never opens or writes your normal campaigns.
- **After a game update the mod does not know**, it switches itself off as before, and now says what that means:
  the list shows your normal campaigns, and what you play is saved in them.
- **Updating no longer loses your place.** The download has no `ddcoop.ini` any more: the mod makes one if
  there is none and leaves yours alone. Copying the old one over yours made you a new player to every host,
  and a host lost the places it kept.
- **Fixed: when a hero broke down while walking and a fight started right after**, the other players' heroes
  went into it without the bonuses and penalties. Every game now shows the affliction or virtue itself, and
  no longer has to load the host's campaign again for it.
- **Fixed: a host who was walking when a player came back kept walking** for as long as the key was held,
  while everybody else waited. The party now stops until that player is in.
- **Fixed: a fight could come apart at its very start** when the host's game took a moment longer to load it:
  the other games did not know yet who was surprised, and went on without it. They wait for it now.
- **Fixed: hallways you walk back through now hold the same for everyone.** Traps and obstacles the party had
  already cleared were still there in the other players' games, and new fights were missing.
- **Fixed: a player who loaded the campaign in the middle of a turn** (FIX DESYNC, or coming back) could roll
  that turn's bleed, blight and Death's Door differently.
- **Fixed: a player who loaded back into a fight that had gone on for some turns** could drift from the others:
  a hero lost bonuses of the skill used last, stress over time hurt by another amount, and after a death that
  game rolled some turns with its own dice.
- **Fixed: an effect used just before a fight could change that fight's dice** for the other players.
- **Fixed: a player who joined could start with the mods of an older save** instead of the host's, and the fights
  then went differently. This is only about joining: a game started without our mod can still come up without its
  mods, and why that happens now and then is not known yet.
- **New warning when a campaign was loaded without all of its mods.** A player's game tries the load once more by
  itself; if mods are still missing it goes back to the menu and says so, instead of playing another fight than
  everybody else. A host is told too.
- **Fixed: a fight could get stuck for the third player** when a player's game died in the middle of their own
  hero's turn, or when the host pressed F10 to stop waiting for somebody still loading. The host now plays that
  player's heroes until they are back, and every game knows it. Whoever finishes loading later gets the fight as
  it is then.
- **The host now sees who everyone is waiting for** while a player is loading.

## 1.6.0 (2026-12-31)
**Every player must update: this version does not play together with 1.5.0, 1.5.1 or 1.5.2.**
- **Everyone keeps their place.** A player who comes back gets their own player number, team and heroes, in
  whatever order you join, also after the host's game was closed or crashed. Heroes passed by hand stay
  passed too.
  - **Fixed:** when two players restarted at the same moment, they could come back as each other.
  - **Fixed:** after a restart of the host's game, the guests were numbered in the order they joined.
- **Somebody new never takes the place of a player who is only away.** The host sees who is away in the
  panel under *Teams*, and presses **Free this place** if somebody is not coming back. If all places are
  taken, the new player is told so.
- **Fixed: a player whose connection died silently** (lost Wi-Fi, a PC switched off) had to wait until the
  host's game noticed. They get their place back at once.
- **Fixed: Player 8's team was not remembered** after a restart of the host's game.
- To know a player again, the game keeps a random number in `ddcoop.ini`. It says nothing about you, and bug
  reports leave it out, along with the names of the players.

## 1.5.2 (2026-12-31)
Works together with 1.5.0 and 1.5.1, but each fix works on the PC that has it, so it is best if everyone updates.
- **Fixed: a player could not join, and was told the disk was full or a DLC was missing when neither was
  true.** The mod said "disk full" whenever Windows refused to save the host's campaign, and showed that to
  the host under "missing DLC".
  - It happened every time if the Windows user name or the Documents folder has letters the PC's own
    language setting doesn't cover, for example Cyrillic or Chinese on an English Windows. That works now.
    The same goes for the folder the game is in: there, the settings, the log and the bug report failed too.
  - For any other reason, the message now says what Windows answered and what to do, for example to allow
    Darkest.exe in Windows' ransomware protection. The disk is only blamed if it really is full.
  - The host's message now names the player, and goes away when they are in or have left. The host no longer
    has to press F10 to play on without them.
- **Fixed: a friend without The Butcher's Circus could not join**, although that free mode has nothing to do
  with a campaign. The Fire's Edge is now checked like the other DLC.
- **Fixed: outside a fight, a guest's hero could get a different affliction or virtue than on the host's
  screen**, for example after a curio or a trap.
- **Fixed: a guest could leave the dungeon alone** after pressing F10. Now the host takes everyone home.
- **Fixed: a fight could get stuck when an afflicted hero refused to make room** for another player's hero.
  Now every game sees the same refusal, and that player can choose again.
- **Fixed: with auto-battle on, a fight could go out of step** when an afflicted hero changed its place. The
  mod then had to load the fight again.
- **Joining is about 8 seconds faster:** the campaign loads as soon as the game's menu is ready.
- **Fixed: a player who joined later was not warned about a missing mod.** Only the first players were.
- The guest's panel says in plain words where the host is.
- If another program is using a save file, joining waits for it instead of failing.

## 1.5.1 (2026-12-30)
Works together with 1.5.0, but the host needs 1.5.1 for these fixes, so it is best if everyone updates.
- **Fixed: over a very slow connection, the host's game could play a guest's hero by itself** at the start
  of a fight, and the fights went out of step. It took a late "I'm in the fight" for "this player is gone".
  A guest whose PC takes several seconds longer to enter a fight could cause it too.
- **Fixed: a player who joined, came back or pressed FIX DESYNC between rooms could miss bonuses** the
  heroes had just got, for example from a camping skill. The host's game now saves right before it sends
  the campaign.
- **Fixed: an item a guest used on their hero could end up on a curio** if the host had that curio's window
  open at the time. The guest's item now waits until the window is closed.

## 1.5.0 (2026-12-30)
- **Every player needs this version** -- it will not connect to 1.4.0 or older.
- **Guests take part outside fights, with their own heroes.**
  - **Camping:** use your own heroes' camping skills in the game's own camp screen.
  - **Curios:** use a curio by hand or with an item from the pack.
  - **Traps:** disarm a scouted trap.

  The host's game does each of these once and every game follows. If two players want the same thing at the
  same moment, the first gets it; if something can't be done, your hero says why. Walking, doors, obstacles,
  resting and loot stay with the host. The host can switch it off in the panel (*Teams*).
- **Guests can use items from the pack outside fights without pressing F10 first:** right-click one, as in
  the normal game. A guest's screen now also shows one of their own heroes selected.
- **Fixed: an item the host used on a curio was also used on the hero in the other players' games.** Holy
  water on an altar, for example, gave that hero a bonus only the guests could see.
- A curio or trap that has been used now looks used on every player's screen.

## 1.4.0 (2026-12-29)
- **Every player needs this version** -- it will not connect to 1.3.0 or older.
- **Fixed: a saved bug report contained your Steam invite code.** "Save a bug report" in 1.2.1 to 1.3.0
  included the code that lets friends join you through Steam. It is masked now, like the password. The old
  code stayed the same for good, so this version replaces it with a new one by itself: a code in a report
  you posted earlier no longer works. Friends need a fresh invite from you. *New invite code* in the panel
  (*Connection*) makes another one whenever you like.
- **One bug report can cover every player.** Each game can send its co-op log to the players in the session,
  and "Save a bug report" packs all of them. The game asks you first and sends nothing before you say yes. The log goes
  only to those players' games, not to a website and not to us. Passwords, invite codes, IP addresses,
  Windows and PC names, Steam ids and e-mail addresses are masked before it is sent.
- Bug reports and logs no longer name your Steam friends, and names with spaces or non-English letters
  are masked too.

## 1.3.0 (2026-12-29)
- **Every player needs this version** -- it will not connect to 1.2.2 or older.
- **Fixed: guests crashed when the party retreated twice from the same room.** After a retreat the
  other players' games walked the party back to a different area than the host's, and the next retreat
  from that room crashed them. Every game now retreats to the same place.
- **Fixed: changing a hero's skills during an expedition only changed them for the host.** The other
  players went into the next fight with the old skills. The change now reaches every player.
- **Fixed: in the Hamlet, the other players could run ahead of the host.** A click the host's own game
  ignored (for example on a notice that was still opening) could still move the other players on, as far
  as the provisions screen. They now stop and wait until the host's screen matches theirs.
- **Your turn:** in a fight, your hero says "Your turn!" when it is yours, and the taskbar flashes if
  the game is in the background. Both can be switched off in the panel (*Battle*).
- **Why didn't my click work?** When the mod holds back a click, your hero says why -- for example
  "The host leads outside of fights." or "Host moves me."
- **Item use explained:** when a guest's item use (outside a fight) is not done, the hero says why,
  e.g. "Couldn't use dog treats: we have none left."
- **Update check:** the panel's title says when a newer DD Co-op is out, with a button to the download
  page. It asks GitHub once at start and sends nothing about you; `update_check=0` under `[ui]` in
  `ddcoop.ini` turns it off.
- **A game where the mod did not finish starting no longer hosts or joins** (it would only fall out of
  step). Restarting the game fixes it; the log says what stopped.

## 1.2.2 (2026-12-11)
- **Every player needs this version** -- it will not connect to 1.2.1 or older.
- **Fixed: the other players stuck a screen behind on Embark.** When the host answered an Embark warning
  ("continue without a full contingent?", "not much food"), the other players' games stayed on the
  previous screen until the host clicked again -- and that click (moving a hero, say) never reached them,
  so they could end up looking at a different party. They now follow the host's answer at once.

## 1.2.1 (2026-12-09)
- **Safer connections.** Every player needs this version -- it will not connect to older ones.
  - The host's game now checks what other players send: a player can only act for the heroes or
    monsters they control, and can't change the party's supplies or the campaign. A modified game
    could do both before.
  - Steam invites no longer carry your password. Friends who join through Steam use a separate invite
    code that only works through Steam, so the password you give people for joining by IP stays private.
  - The panel warns when a password is short. Press *New code* for one that can't be guessed.
  - A stranger who keeps trying the wrong password no longer locks everyone else out for a few seconds.
- **Fixed: a hero at Death's Door could live on one screen and die on another.** At the start of a
  hero's turn the game rolls bleed, blight and the Death's Door check; each player's game rolled them with
  its own dice, so a hero could survive for one player and die for another. Every game now uses the host's.
- **The host's Hamlet waits while the other players load in.** After an expedition, or when a campaign
  opens in the Hamlet, the host can't buy, recruit or embark until everyone has arrived -- so nobody
  arrives to a Hamlet that has already changed. (F10 stops waiting.)
- **Fixed: one game's broken or crafted message could crash the other player's game** (mod lists,
  supplies, fight tiles, a campaign that never ended).

## 1.2.0 (2026-12-06)
- **Fixed: a guest stuck on the embark screens behind a warning it could not close.** When the
  host pressed Embark before a guest's party had caught up (for example the guest still showed
  three heroes), the guest's game raised its own "are you sure?" warning that nobody could click,
  and it stayed on screen even inside the dungeon. Guests no longer show the Embark button's
  warnings; they follow the host's answer.
- **Guests can use items on their own heroes outside fights** (Dog Treats, bandages, herbs...). Before,
  only the host could, so the host had to take over the Houndmaster to feed the hound. The host's game
  makes the use and every player's game follows it, so nobody goes out of step. In fights a guest
  uses items on their own hero's turn, as before. Firewood stays the host's: the host decides when to
  camp.

- **Join through Steam -- no VPN, no port forwarding.** The host presses *Invite Steam friends*
  (Steam's own invite window) and a friend who accepts joins straight away, without typing an address
  or the password; their game is started for them if needed. The connection runs over Valve's relay
  network. With the overlay off, *Copy invite* / *Paste invite* does the same through any chat. Joining
  by IP still works as before.
- **Up to 8 players.** The Teams table grows past four: anyone after the fourth player joins as a
  Spectator, and the host can move them to Heroes or Monsters like anyone else. Every player needs this
  version -- it will not connect to older ones.
- **Fixed: a hero at Death's Door after a trap or a curio** (outside a fight) was at Death's Door on
  the host only. The guest's game now loads the host's save when that happens.
- **Fixed: The Collector (and other surprise encounters) could appear for one player and not
  another.** Every game now gets the encounter the host's game rolled.
- **Fixed: the Farmstead split when a player controls the monsters.** Monsters that save a skill for
  later -- the Foreman's extra Hasten Sowing turn, the Scarecrow, the Plow Horse -- kept their countdown
  only on the game controlling them, so the Foreman took an extra turn on one screen only. Every game
  now keeps the same countdown.
- **Fixed: a crash when a monster controlled by a player used a skill on itself** (for example the Plow
  Horse), and a crash when a guest left the campaign while its game was still writing a save.
- **Fixed: a monster controlled by a player could hit or guard the wrong unit.** Clicking a hero
  could strike a different hero, and the Pelagic Guardian's guard could land on another monster.
  Every game now uses the exact unit the player clicked.
- **Fixed: a monster turn with nothing it can use could leave the fight waiting** for a turn that
  never came.
- **The co-op panel no longer spreads over the screen in a fight.** It starts folded at the top
  left and only opens when you click it; the host's battle table is now its own section, folded
  until you open it.
- Removed leftover diagnostic code that only wrote to the log, so the log is shorter and the game does
  a little less work each frame.

## 1.1.3 (2026-11-13)
- **Every player needs this version** -- it cannot play with 1.1.2.
- **Fixed: FIX DESYNC was needed after every fight when players use different game languages.**
  The games matched monsters by their on-screen names, which differ between languages; they are
  now matched by the game's internal id, the same in every language.
- **A fight that starts with different monsters for a guest now puts itself right.** Each game
  picks a fight's monsters itself, and two games with different mods can pick different ones --
  players had to press FIX DESYNC at the start of every fight. A guest now compares its monsters
  with the host's as the fight begins and loads the host's fight by itself when they differ. If it
  happens again in the next fight, the log says the two games most likely have different mods:
  the host and every guest need exactly the same mods enabled.
- **Fixed: monsters that hit a random extra hero split the fight.** Pelagic Shamans, Crones,
  Prophets, Swinetaurs, Crocodilians and others sometimes hit one more hero than usual. When the
  host's game rolled that and a guest's did not, the extra hero took the hit on one screen only.
  Every game now hits the same heroes.
- **Fixed: two identical monsters could be mixed up between games** partway through a fight, so a
  hit on one landed on the other.
- Names with accents or in other alphabets (French, German, Polish, Russian, Chinese...) are no
  longer cut short in the co-op log.
- **Fixed: a fight could split on its first turn after a hero gained a virtue or affliction while
  walking.** Guests got the virtue without its bonuses (a slower hero), so the turn order differed.
- **Fixed: a guest could freeze for good when the host reloaded its fight** while the guest was
  about to play a move it had already received.
- Guests no longer wait on the "Press SPACE to continue" loading screen when a second reload is
  already on its way.
- **Monster players can aim guards and heals at their own monsters**, by clicking the ally in the
  battle or in the panel's "its allies" row (or pressing its rank number). The monster itself is
  greyed out where the skill cannot target it. A guard picked by the last monster standing could split the fight; a skill with
  nobody to reach can no longer be picked.
- **Faster joining:** a guest loads the host's game once when the host starts in a dungeon, not
  two or three times.
- **Fixed: a hero could become afflicted on one screen and virtuous on another.** When a bleed or
  blight pushed a hero to 100 stress at the start of a turn, each game rolled the result itself.
  The host's roll is now used everywhere, so the hero fights with the same strengths and
  weaknesses on every screen.
- **Fixed: a failed retreat split the fight.** When the host pressed Retreat and the roll failed,
  the host's game spent that hero's turn and moved on while every guest kept waiting for it --
  the fight then had to be reloaded. A failed retreat now spends the same turn on every game.
- **Fixed: the game could hang when quitting** (seen most on the host) and had to be closed by force.
- Less work every frame and much smaller logs: leftover developer instruments are gone, including
  three that were switched on in every player's game.

## 1.1.2 (2026-11-08)
- **Works with the Darkest Dungeon update of 6 November 2026.** That game update moved parts of
  the game's memory layout, so earlier versions of the mod switch themselves off on it.
- The host's panel no longer says a guest "is reloading your Hamlet" when that guest is on another
  screen -- guests have not reloaded in the Hamlet since 1.1.1. It now says the guest catches up
  when the party embarks.

## 1.1.1 (2026-10-25)
- **Every player needs this version** -- it cannot play with 1.1.0.
- **Fixed: guests crashed when the host recruited at the Stage Coach** (or dragged a
  hero in the Hamlet). Guests no longer leave the campaign while a hero is held on the
  mouse.
- **Guests no longer go back to the main menu in the Hamlet.** Each guest still checks
  its Hamlet against the host's (now ignoring harmless differences such as roster order
  and internal counters); if it does differ, the guest sees a note instead, and the host's
  save puts it right when the party embarks, as it always has. FIX DESYNC in the panel
  still corrects it at once.
- **A guest that arrives while the host is inside a building now opens that building
  too**, instead of waiting on the town view and missing what the host does there.
- **Fixed: a host's click in the Hamlet could be swallowed by a guest's co-op panel**,
  leaving that guest behind and making it reload. The host's clicks now always reach the
  guest's game.
- **Fixed: a guest froze for several seconds on entering each room** on some PCs.
- **A joining guest's game no longer stops on the intro** when it restarts itself to load
  the host's campaign (the intro could not be clicked away while the join was running).
- Startup no longer writes two alarming "EXCEPTION" lines into a guest's log.

## 1.1.0 (2026-10-24)
- **Every player needs this version** -- it cannot play with 1.0.0.
- **A password for every game, and an encrypted connection.** The host presses
  *New code* (or types a password), the guests type it with the host's address, and a
  wrong one is turned away. The password never crosses the network, and everything
  after it is encrypted -- safe even with a forwarded port.
- **Fixed: attacks on a summoned monster hit the wrong creature on the guests**
  (seen on the Necromancer Apprentice: a hero struck a fresh Bone Soldier on the host
  and the Necromancer himself on the guests). Monsters raised in the middle of a round
  are now known to every player straight away.
- **Fixed: a guest could start a fight again after it was won** (after loading into a
  fight, e.g. joining or reloading mid-fight): that guest fought it a second time alone.
- **Fixed: guests sat out a corridor fight** (most often with a faster-walking mod): the
  host fought alone and, when the first turn was a guest's hero, every game stood still.
  Guests now stop on the fight's spot as the host does; if a guest's fight ever fails to
  start anyway, the host sends it the fight within seconds instead of waiting for good.
- **Fixed: a trap's debuff only hit the host's hero** (e.g. the Cove's Lurker trap, -SPD):
  the next fight's turn order differed between players and a reload was needed. Trap
  effects, and the reward for disarming one, now reach every player.
- **Fixed: auto-battle (F8) played a turn while another player was loading the fight**,
  which put that player's turn order out of step.
- **Fixed: the mod wrote a debugging file that kept growing** (`ddcoop_battle.txt` next to
  the game, tens of megabytes after a few sessions). It is no longer written; you can delete it.
- **IP addresses are hidden on screen** (panel and log window), for streaming. Tick
  *Show* next to Host IP to see them.
- **Fixed: the game froze for up to 2 minutes on enemy turns** when the game played a
  monster the mod could not hold for a moment.
- **Fixed: a guest froze at the start of its second (or later) fight** after a corridor
  fight; the host waited for ever.
- **Fixed: retreating from a fight sent a guest back to its main menu.**
- **Fixed: a guest that finished a fight first was made to reload.**
- **Fixed: curio and trap effects** (and damage over time while walking) could come out
  differently on a guest when two happened close together.
- **The Hamlet is shared:** every player sees the host's Hamlet as the host uses it --
  buildings, purchases, upgrades -- whatever the size or shape of each player's window.
  Each guest checks its estate against the host's every time the game saves; if they ever
  differ, that guest reloads the host's save by itself (a few seconds) while everyone waits.
  Guests watch; the host runs the town. A guest's Escape no longer opens its game menu in
  the Hamlet or while walking -- to leave, open the panel (F9) and press *Leave to main menu*.
- **Fixed: the host's Escape could send a guest to the main menu or the desktop.** If a
  guest's Hamlet showed another screen than the host's (e.g. a building had closed on the
  guest only), the host's Escape opened the guest's game menu and the host's next click
  landed on *Exit*. Each game now knows which screen it shows; a guest on another screen
  stops following the host's clicks until both show the same one again (both are told on
  screen), and a guest left inside a building reloads the host's Hamlet by itself. The
  host's own game menu is never shown to the guests.
- **The embark screens are shared:** guests see the quest map, the party being picked and
  the provisions as the host uses them, so everyone can talk heroes before setting off. A
  guest that falls behind (after a reload, say) catches up by itself, and if a guest's party
  ever shows differently, its screen lists the host's party -- the one that sets off.
- **Fixed: the Farmstead froze after *Onward*** (neither Onward nor retreat worked). The mod was
  passing the game a broken frame time; anything timed only by it stood still.
- **The Farmstead's waves play on every machine -- no more reloads.** When the host presses
  *Onward*, every guest moves on by itself, and each wave (its area, its monsters, the
  reinforcements during the fight) comes out the same everywhere: the guests' games roll it
  from the host's dice and check the result. Only a guest whose wave came out differently
  reloads the host's save. Fixed with it: a black screen on guests after Onward, and guests
  starting a wave fight of their own with different monsters.
- **Fixed: in a fight that gained monsters (reinforcements, a new wave), a guest could hit
  the wrong monster** or -- as the Monsters player -- be given the wrong monsters and wait
  for ever on the right one. Fixed for decisions that arrive before a guest has caught up
  with the new monsters, too.
- **Fixed: a guest's game crashed when the host pressed Embark**, and guests reloaded at
  Embark for no reason.
- **Fixed: the Monsters player's game crashed at the end of a fight** (as its last monster
  died), every few fights.
- **Fixed: a guest reloading again and again in the middle of a fight** -- at the start of a
  new round the mod could mistake whose turn it was and ask for the host's save for nothing
  (most often in the Farmstead, with its reinforcements). Likely the "resync every few
  fights" players reported.
- **Fixed: every game could freeze for good** when a guest asked for the host's save during
  a fight the host's game had not saved yet. That guest now reloads when the fight ends.
- **Fixed: a guest could be sent to its main menu** while the host clicked through the
  Hamlet's menus, after that guest had reloaded.
- **Fixed: a corridor fight could stand still for good** on a guest (taken for a fight
  that never started, and waiting on an animation outside a battle).
- **Crash reports:** if the game crashes, the mod writes a crash file
  (`ddcoop-crash-<time>.dmp`) beside its log, and the next start says when a session did
  not close normally and what it was doing. The file stays on your PC; send it if asked.
- **Cursor dots in the Hamlet**, one per player, in that player's colour with their name.
- **Display names:** choose the name the other players see (panel, *Display name*).
- **A log window** opens with the game, so you can see what the mod is doing live (it
  closes with the game; `window=0` under `[log]` in `ddcoop.ini` turns it off). Problems
  are in red, warnings in yellow.
- **"Save a bug report" button** in the panel: one zip with your logs and settings, with
  personal details (addresses, user and PC names, Steam ids, e-mail) masked.
- **Ping** to each player in the panel; a guest that cannot reach the host retries
  gently instead of many times a second.

## 1.0.0-dev
- **Every player needs this version** -- it cannot play with any earlier one.
- **Teams, and up to four players.** The host puts each player on Heroes, Monsters or
  Spectators (panel, *Teams*). Players on Heroes share the party; players on Monsters
  share each fight's monsters; with nobody on Monsters the game plays them. Everyone
  starts on Heroes, so by default this is now co-op against the game -- move a player to
  Monsters for the old "one of you is the dungeon" game. The host can pass any unit to a
  teammate, a player one of their own.
- **The host can set the teams before anyone joins.** The Teams panel lists all four
  places from the moment you host; each player arrives on the team chosen for them.
  Moving a player who is in a fight now takes effect when that fight ends, instead
  of handing their units over turn by turn while it is being played.
- **Who plays what is written on the fight.** Each unit has its player's number
  (P1 is the host, P2-P4 the guests) at the left end of its health bar; your own
  are green. Monsters the game plays have none.
- **Fixed: a joining player could load the campaign without its Workshop mods** --
  modded skins reset, modded rules (walking speed, classes, monsters) missing on that
  player only, with no error. The game lists its Workshop mods in the background
  after it starts; the automatic join could load before that had finished. It now
  waits until the game says the list is ready.
- **Fixed: a campaign loaded straight into a fight gave every hero to the host.**
  The party is now dealt out among the Heroes players there too.
- **Fixed: the host's game could close at the start of a dungeon** (two of the game's
  threads used the mod's message queue at once).
- **The game never hosts or joins by itself.** Your last Host / Join choice is no
  longer remembered for the next launch: press Host or Join in the panel each time.
- **Developer settings are ignored.** This build listens only to the port, the host
  address, the teams and the window size in `ddcoop.ini`; auto-battle is off until
  you press F8.
- **The host runs the campaign; guests play in fights.** Walking, curios, camping,
  retreating and the Hamlet are the host's. A guest plays its own units' turns and
  nothing else: it cannot use items outside a fight or on someone else's hero, and it
  cannot retreat on its own (it could before, and left the others in the fight).
- **A guest can use an item on its own hero during that hero's turn**, and every other
  player sees it happen.
- **The party walks on the guests' screens.** It used to hop along in steps with no
  walking animation.
- **No more time limits.** Your input is held on another player's turn for as long as it
  is their turn (it used to come back after 60 seconds), a monster is never handed to the
  AI because its player took a while (it was, after 90 seconds), and a fight that has
  gone out of step is noticed from what the games tell each other and repaired at once,
  instead of after 20-30 seconds of waiting.
- **F10 (guest, "let me click")** stays on until you press it again or the next fight or
  screen, instead of 60 seconds.
- **When a player is loading in, every player's game waits for them** -- the host's,
  the monsters the game plays, and every other guest. Nothing is chosen or played
  anywhere until they are in. F10 on the host stops waiting. The games keep running
  while they wait: units simply stand where they are (an earlier build of this version froze
  the host's picture for the whole wait).
- **Fixed: a player on Monsters who joined, rejoined or reloaded during a fight could
  not act**, and the fight stopped on their monsters' turns. Their game was never told
  which monsters were theirs.
- **Rejoining in the middle of a fight puts you on the right turn.** A player who
  dropped, or pressed FIX DESYNC, during a fight could come back one turn behind
  everyone else and need a second reload. Two causes, both fixed: the host could
  play one more turn after sending the fight, and the game itself reloads a fight a
  turn early whenever a unit has died earlier in the round.
- **A player who drops keeps their heroes.** The host plays them while that player
  is away and they go back to their owner on return. Before, the whole party was
  dealt out again each time anyone dropped or came back.
- **Each round's turn order is rolled from the host's dice**, which fixes a turn-order
  split seen about once in four fights.
- **If a player drops out, the others play on**; their units pass to other players.
- **Every game keeps its own saves.** A game that joins now keeps the campaigns it
  receives in a folder of its own (`DDCoop\joined`), locked to that game while it
  runs: it can no longer fill up or touch the campaigns you host, and two games on
  one PC can never be given the same folder (three were, and two crashed). A guest
  can no longer run out of save slots. Joined campaigns can be imported to carry on
  as your own.
- **One game per campaign.** A campaign already open in another game window on the
  same PC cannot be written by a second one; that window says so instead.
- **A host's campaign is saved complete or not at all.** A copy that could not be
  written in full used to be left half old, half new, and was then loaded.
- A game that presses Join closes and reopens once as the campaign arrives, then
  loads it by itself (it used to do so only the first time it joined a given host).
  The panel says so before it happens.
- **Fixed: guests could be left out of a corridor fight.** When the host walked a
  corridor from its far end, the guests' copy of that corridor was back to front: the
  fight was on a different tile there, so it never started for them, and curios, traps
  and obstacles were drawn at the wrong end. Corridors now face the same way for
  everyone.
- **Fixed: with a faster-walking mod, the guests' party lurched forward in jumps.**
  It could not get up to the host's speed and was snapped ahead several times a
  second. It now keeps the host's pace.
- Includes everything from the 0.7.2 test build below.

## 0.7.2-dev (test build)
- **Both players need this version** -- it cannot play with 0.7.1.
- **Items used during a fight now happen on both screens.** Before, a torch, bandage or
  holy water used mid-fight only happened for the host.
- **Bleed, blight, buffs and debuffs from curios and traps now reach the guest's heroes**,
  with the same result as the host's -- and they wear off on both screens at the same
  time as the party walks.
- **FIX DESYNC works during a fight.** The guest reloads straight away instead of after the
  fight, and the host's game waits for the guest to come back before anyone moves.
- **Fixed: after the whole party died, the guest could stay on the defeat screen** while
  the host went back to the Hamlet.
- **Fixed: a monster could get the wrong health after another one died** (the two games
  mixed up which creature was which).
- **Fixed: joining from the panel left the guest unable to command monsters.** The first
  monster turn never asked the guest and the fight waited for ever (F8 was the only way
  out). Choosing Join in the panel now switches on everything the guest needs.
- **The guest no longer loots or sees the hero toolkit.** Its loot screens close by
  themselves (the guest's inventory already follows the host's), and the hero portrait
  and skill bar are hidden while it follows the host -- it commands the monsters.
- Checked in co-op: retreating (and walking back into the fight), heroes breaking under
  stress (both players see the same affliction), heroes dying and a lost expedition.

## 0.7.1
- **Works with the Steam update of 23 September 2026.** The mod had switched itself off
  on that build ("game build not supported"); it now supports it. The previous game
  build is no longer supported.
- **Fixed: a fight could freeze on the monster player's turn** once any creature had
  died. The last monster in the turn order was never offered to the player, so both
  games waited for ever.
- **Commanding monsters is steadier.** The question no longer jumps to a monster whose
  turn has not come yet (or one that is stunned or about to die), so a skill and target
  you have picked are no longer thrown away. It also no longer pops up again right after
  you answer; a second answer there could quietly decide that monster's next turn.

## 0.7.0
- **Works with the Steam update of 14 September 2026.** The mod had switched itself off
  on that build ("game build not supported"); it now supports it. The previous game
  build is no longer supported.
- **Camping works in co-op.** The guest's campfire opens with the host's, leaves the
  meal when the host has eaten, gets every camping skill the host uses, and breaks
  camp with the host. Both games roll the same campfire and night-ambush dice, so an
  ambush happens on both or neither.
- **Moving a hero in a hallway no longer reloads the guest.** The move is sent
  across instead, and the guest's heroes stay where the host's are (they used to fly
  off-screen and be missing in the next room).
- **Fights no longer drift apart because of upgraded skills.** The guest was using
  the un-upgraded version of the host's heroes' skills (5% less accuracy per level, and
  weaker hits), so the same dice hit on one machine and missed on the other.
- **The guest's torch follows the host's exactly.** It used to burn down on its own
  between updates, which could put the two games in different light when a fight began.
- **Loot and other items the host picks up now appear for the guest too.**
- **The guest knows the same map** as the host's party, and **spends the same
  supplies** (food at camp and to hunger, torches).
- **Fights no longer drift apart on an affliction.** Resolve checks at 100 stress
  roll the same on both machines, so turn order stays in step afterwards.
- **A guest joining during a fight** now loads the fight after the current action
  finishes, instead of one turn behind.
- **Save points show when and where** they were made ("in The Cove").
- README: what to do if antivirus removes the DLL or Windows blocks the download.

## 0.6.0
- **Your Host/Join choice no longer sticks.** It applies to that session only,
  so pressing Play in Steam always gives you your ordinary single-player game.
  Previously the choice was remembered forever, and a player who had joined a
  friend once found themselves commanding the monsters in their own campaign.
- **Trinkets sync completely**, including taking one off with nothing to replace
  it, and now in the Hamlet as well as the dungeon. Trinkets change damage and
  resistances, so the two parties were quietly fighting with different numbers.
- **Stress follows the host** during a fight, as HP already did.
- **The guest is held at the main menu** while its game is steered into the
  host's campaign, with a banner saying so. Loading screens are never held --
  when the game asks you to click to continue, click.
- **Guest: F10** hands your input back for 60 seconds, for the game's own
  screens (the quest-complete prompt above all). It restores itself.
- **Save points:** Delete, and a confirmation before overwriting one. The
  campaign a Load replaces is kept as "before restore", now three deep.
- **DLC:** if the host's campaign needs DLC the guest doesn't have, the guest is
  told which, at campaign load rather than at the menu.
- Known gap: retreating from a fight may not be available. Under investigation.

## 0.5.4
- **Save points:** keep a fight or a dungeon entrance and come back to it later
  (Co-op saves → Save points). The guest picks up a restored campaign when it
  rejoins.
- **A stuck turn now says so** on screen and in the log, instead of both games
  running with neither able to act.
- **Fixed: "no occupied save slot"** when joining or loading a campaign. The mod
  could look at the menu's save list before the game had finished reading it.
- The log is much shorter: the developer detail needs `verbose=1` in
  `ddcoop.ini`. Bug reports stay readable.

## 0.5.3
- **Fixed: the fight freezing when a hero passes or moves** on their turn (the
  other game waited forever for that turn). The same fix covers the guest's
  monsters moving.

## 0.5.2
- **Fixed: the guest sitting out a corridor fight** when its copy of the map
  disagreed with the host's (it saw a trap where the host had a battle). The
  host's tile now wins and both players start the same fight.

## 0.5.1
- **Fixed: the guest getting stuck on the host's hero turns** (e.g. a party-wide
  buff). The guest no longer needs the `-enable_autobattle` launch option; it
  sets what it needs itself.
- **Fixed: one side surprised, the other not.** The host now decides who is
  surprised and the guest's battle follows.
- **FIX DESYNC during a fight** now waits and runs when the fight ends, instead
  of reloading the guest into an older copy of the fight.
- The mod's panel should now be clickable in fullscreen (not yet confirmed —
  please report).
- The guest writes received saves safely (never half-written), so a restarting
  guest's menu always sees the campaign.
- A save slot emptied from the game's menu is correctly seen as free.
- "Restart the game now" after Import works when a second game window is open.

## 0.5.0
- Checks the game version: on an unsupported Darkest Dungeon build the mod
  switches itself off and says so, touching nothing.
- Checks the mod version between host and guest (**VERSION MISMATCH** notice).
- The settings file now holds only player settings.

## 0.4
- Co-op saves live in their own folder (`Documents\Darkest\DDCoop`); your own
  saves are never read or written while the mod is installed.
- Each host's campaign gets its own co-op slot on the guest; nothing is ever
  overwritten. **Import** copies one of your campaigns into co-op.

## 0.3
- Host / Join / Splitscreen buttons in the game; roles remembered.
- The campaign travels over the connection, so the guest can be on another PC.
- FIX DESYNC reloads the guest from the host's save.
