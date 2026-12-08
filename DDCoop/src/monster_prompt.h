#pragma once
#include <cstdint>

namespace ddc {

// What player 2 is being asked, in a form the overlay can draw.
//
// The keyboard stays: 1-9 picks a skill, a click picks a target. What was
// missing is any way to SEE what the options are. The prompt only ever said
// "press 1-2", and the detail that decides the choice -- which skills can even
// be used from where the monster is standing, what each one can reach -- existed
// only in a log file the player would have to alt-tab to.
//
// So the prompt publishes here and the overlay renders it. This is display data
// only: it never decides anything, and monster_control still owns the input.
constexpr int kMaxPromptSkills = 8;

struct PromptSkill {
    int32_t  id;            // Skill+0x4C, the hash used on the wire
    unsigned launch_mask;   // ranks the ACTOR must stand in to use it
    unsigned target_mask;   // ranks it can reach
    bool     needs_targets;
    bool     legal;         // launch_mask & the rank this monster occupies
};

struct MonsterPrompt {
    bool     active;
    bool     awaiting_target;   // false = choosing a skill, true = choosing a target
    char     name[48];
    unsigned rank_mask;         // where this monster is standing
    int      count;
    int      chosen;            // skill index once picked, -1 while choosing
    PromptSkill skills[kMaxPromptSkills];
};

// Set by monster_control while a prompt is up; cleared when it resolves.
void SetMonsterPrompt(const MonsterPrompt& p);
void ClearMonsterPrompt();
void SetPromptAwaitingTarget(int chosen_skill);

// Read by the overlay each frame.
const MonsterPrompt& CurrentMonsterPrompt();

// Every monster this side commands, refreshed as the battle runs.
//
// The prompt panel could only ever draw while the game was PAUSED waiting for an
// answer -- and a paused game does not redraw the scene, so presenting anything
// meant swapping stale buffers and the result flickered. Fighting that is
// guesswork about the driver's swap chain.
//
// So the same information is published continuously instead. It is on screen
// while the game is running and rendering normally, which means the player has
// already read it by the time their turn arrives. The title bar still carries
// the actual question, because SetWindowText needs no frame at all.
constexpr int kMaxOwnedMonsters = 8;

struct OwnedMonsters {
    int count;
    MonsterPrompt entries[kMaxOwnedMonsters];
};

void SetOwnedMonsters(const OwnedMonsters& m);
const OwnedMonsters& CurrentOwnedMonsters();

} // namespace ddc
