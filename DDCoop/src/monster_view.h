#pragma once
#include <cstdint>

namespace ddc {

class Resolver;

// What the guest's monster UI draws (MILESTONE-monster-ui.md, phase 1).
//
// The existing MonsterPrompt is a LEGALITY record: which skills may be used from
// where the creature stands. That is all commanding one ever needed, and it is
// nothing like enough to put on screen -- it has no health, no stats, no skill
// names, and nothing about the heroes being shot at.
//
// This is the presentation record. Every field below was confirmed in a live
// fight rather than guessed (see NEXT-SESSION.md); the ones that could not be
// confirmed are simply absent, so the UI shows a placeholder instead of a
// plausible-looking lie.
constexpr int kViewSkills = 8;
constexpr int kViewMonsters = 8;
constexpr int kViewHeroes = 4;

struct ViewSkill {
    char     name[32];      // Skill+0x08  ("munch")
    char     category[24];  // Skill+0x50  ("melee")
    int32_t  id;            // Skill+0x4C
    unsigned launch_mask;   // Skill+0x3A4, ranks it can be used FROM
    unsigned target_mask;   // Skill+0x3A8, ranks it can HIT
    bool     needs_targets; // Skill+0x3AF
    bool     legal;         // launch_mask & the rank this monster occupies
    // CANDIDATES, not confirmed. A live dump of "munch" read 0.88 and 0.12 at
    // Skill+0x380 / +0x384, which match the shape of the accuracy and crit the
    // hero tooltip shows ("ACC base: 85"). Shown as measured and labelled as
    // unconfirmed rather than presented as fact -- a wrong number on a tooltip
    // is worse than no number, because it is believed.
    float    acc;           // Skill+0x380
    float    crit;          // Skill+0x384
};

struct ViewMonster {
    unsigned guid;
    char     name[48];       // display name, class+0x89
    char     id_name[48];    // internal id, class+0x08 -- the key for art
    float    hp;             // actor+0x1038
    float    hp_max;         // class+0xB98
    float    resist[6];      // class+0xB10: stun, blight, bleed, disease, ?, move
    unsigned rank_mask;      // actor+0x1088
    int      skill_count;
    ViewSkill skills[kViewSkills];
};

// The other side of the fight, so the guest can see what it is aiming at.
struct ViewHero {
    unsigned guid;
    char     name[48];
    float    hp;
    float    stress;
    unsigned rank_mask;
    bool     alive;
};

struct MonsterViewData {
    int         monster_count;
    int         hero_count;
    ViewMonster monsters[kViewMonsters];
    ViewHero    heroes[kViewHeroes];
};

// Phase 0's instrument. Developer setting ([diag] struct_dump=1); no release
// ships it. Kept because every field above came from it, and the next unknown
// field will come from it too.
void InstallMonsterView(int struct_dump);
void DumpMonsterStructs(uintptr_t actor, uintptr_t skill_begin, int skill_count,
                        const char* name);

// Fill one monster's view record from a live actor. Returns false if the actor
// cannot be read, in which case nothing is published for it -- a half-read
// creature would draw as a monster with no health and no name.
bool ReadMonsterView(uintptr_t actor, unsigned guid, unsigned rank_mask,
                     const char* fallback_name, ViewMonster* out);

// Fill one hero's view record. The guest sees these as targets.
bool ReadHeroView(uintptr_t actor, unsigned guid, unsigned rank_mask,
                  const char* fallback_name, ViewHero* out);

// Published by the battle probe each time it rebuilds the board; read by the
// overlay every frame.
// One of a monster's ActorCombatSkill records, by index. The per-skill fields
// (name +0x08, id +0x4C, category +0x50, rank masks +0x3A4/+0x3A8) sit at the
// same offsets as a hero's, so a monster skill can stand in wherever the engine
// wants A SKILL -- only the array stride differs, and that does not matter once
// a single record has been picked out.
uintptr_t MonsterSkillAt(uintptr_t actor, int index);

void SetMonsterViewData(const MonsterViewData& d);
const MonsterViewData& CurrentMonsterViewData();

} // namespace ddc
