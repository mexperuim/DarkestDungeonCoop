# Where to look

For each kind of change: the files to read, and the tests that cover it. Quick tests are
`python tools\qt.py <name>`; the others are their own scripts in `tools\`. Every file in `DDCoop\src` is
listed once under its main job (the build checks that).

| You want to change... | Read | Test |
| --- | --- | --- |
| **who commands which unit**, teams | `seats`, `controller`, `guid_map` | `fight`, `foreign_move`, `camp_test.py four` |
| **a turn in a fight**: deciding, sending, playing it | `battle_probe` (start at `PollBattleState`), `action`, `player_monster`, `target_probe`, `brain_cooldowns` | `fight`, `lag1000`, `glag4000`, `camp_test.py fightgone` |
| **dice**: initiative, bleeds, afflictions | `rng_probe`, `initiative_sync`, `turn_dice_sync`, `load_memory`, `resolve_sync` | `fight`, `stress95`, `deathsdoor`, `break_at_fight`, `prop_test.py afflict` |
| **are the games still the same?** | `desync`, `resync`, `sync_barrier` | `fight`, `camp_test.py drop` |
| **playing monsters**: the panel, targets | `monster_control`, `monster_panel`, `monster_prompt`, `monster_tooltip`, `monster_view`, `skill_info`, `art`, `hero_ui_guard`, `hover_probe` | `monster_pick`, `monster_ally` |
| **walking, rooms, torch, retreat** | `movement`, `tile_fight`, `retreat_probe` | `cove_walk.py`, `cove_full.py` |
| **camping** | `camp_probe` (all games follow the host), `camp_ask` (a guest's own skills) | `camp_test.py camp`, `late`, `off`, `ambush`, `drop`, `four` |
| **curios and traps** | `prop_ask` (a guest's own), `effect_sync` (what they do to a hero) | `prop_test.py hand`, `item`, `both`, `mixed`, `disarm`, `trapboth`, `gone`, `hostopen`, `badasks`, `crate`, `lootopen`, `shovel` |
| **items, loot, trinkets, skills** | `item_sync`, `trinket_sync`, `skill_select` | `inv_host`, `inv_guest`, `item_outside`, `item_refused`, `item_not_mine`, `skill_swap`, `prop_test.py pack`, `trinket` |
| **the Hamlet** on every game | `hamlet_mirror`, `hamlet_cursors`, `guest_ui`, `drag_watch` | `embark`, `embark_behind`, `hamlet_ignored_click` |
| **the Farmstead** | `wave_sync` | by hand (`--seed farmstead`) |
| **joining, campaigns, saves** | `join`, `save_transfer`, `save_isolation`, `coop_slots`, `storage_mode`, `game_state`, `mod_check`, `dlc_check`, `utf8_files` | any session, `camp_test.py drop` |
| **the network** | `net`, `net_auth`, `player_key`, `player_places`, `steam_link` | `steam_invite`, `invite_direct`, `lag300`, `prop_test.py badasks` |
| **what a player may click** | `input_gate`, `append` | `item_not_mine`, `prop_test.py gone`, `camp_test.py off` |
| **the co-op panel, notices, names, hero speech** | `overlay`, `player_names`, `hero_say`, `window_label`, `update_check` | look at it: `coop.py shot` |
| **logs and bug reports** | `log`, `shared_log`, `bug_report`, `crashinfo` | `shared_logs` |
| **starting up** | `dllmain`, `frame_hook`, `autolaunch`, `instance_bypass`, `settings_file` (a fresh ddcoop.ini), `ini_gate`, `version`, `iat` | any session, `update_test.py` |
| **a new game version** | `dd_offsets`, `game_version`, `resolve`, `rtti`; [GAME-UPDATE.md](GAME-UPDATE.md) | `update_game.py` runs them |
| **reading the game's memory** | `mem` | `fight` |
| **the test tools' side of the mod** (never in a release) | `remote`, `hero_ai`, `screenshot`, `assert_skip`, `mute` | - |

## Rules that hold everywhere

- **State, not clicks.** What the games agree on is compared and repaired; a replayed click is only a view.
- **The host decides, once.** A guest asks; the host checks, does it, and every game follows. Every request
  gets an answer.
- **No timers.** Wait for something that has been reported, never "after N seconds". An old report is not a
  fact while something is still on its way (`NetLinkQuiet`).
- **Write only what the game would write itself**, at a point where it would.
- **A changed network message needs a new `kProtocolVersion`**, and game addresses live in `dd_offsets.h`.
  The build stops otherwise (`tools\check_source.py`).
