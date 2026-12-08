#pragma once

namespace ddc {

// What a monster skill IS, read from the game's own data files -- never from
// memory, and never written anywhere.
//
//   monsters/<id>/<class>/<class>.info.darkest
//       skill: .id "ball_and_chain" .type "ranged" .atk 82.5% .dmg 2 4 .crit 12%
//              .effect "Stun 1" "Reaver Ball Push 1A" .launch 1234 .target 34
//   effects/base.effects.darkest
//       effect: .name "Stun 1" ... .stun 1 ...
//   localization/miscellaneous.string_table.xml (the English block)
//       str_monster_skill_ball_and_chain -> "Ball and Chain"
//
// The memory side (monster_view) says which skills a creature has and whether
// they can be used from where it stands; this says what they do, in words a
// player reads on a hero's tooltip. Anything not found is left empty and the
// panel shows what it has -- a modded creature whose files live elsewhere still
// gets its prettified internal name.
constexpr int kSkillInfoEffects = 6;

struct SkillInfo {
    bool found = false;           // the .info.darkest line was found
    char name[48] = {};           // localized; empty if the string table lacks it
    char type[16] = {};           // "melee", "ranged"
    float atk = -1.0f;            // accuracy as a fraction, <0 unknown
    int dmg_lo = -1, dmg_hi = -1; // damage range, -1 unknown
    float crit = -1.0f;           // crit chance as a fraction, <0 unknown
    bool target_all = false;      // ".target ~1234": hits every listed rank at once
    bool targets_allies = false;  // ".target @4321": the creature's own side (guards, heals)
    bool self_target_ok = true;   // ".self_target_valid False" forbids aiming at itself
    unsigned target_ranks = 0;    // ".target @4321" -> bits 0-3 for ranks 1-4 (0 = none listed)
    int effect_count = 0;
    char effects[kSkillInfoEffects][56] = {};   // "Stun", "Bleed 2 a round for 3 rounds"
};

// class_id is the creature's class ("swine_reaver_A"), skill_id its internal
// skill name ("ball_and_chain"). Files are read once and cached.
bool LookupMonsterSkill(const char* class_id, const char* skill_id, SkillInfo* out);

} // namespace ddc
