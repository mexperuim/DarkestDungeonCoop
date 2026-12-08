// monster_prompt.cpp -- what player 2 is being asked, for the overlay to draw.

#include "monster_prompt.h"

#include <cstring>

namespace ddc {
namespace {
MonsterPrompt g_prompt{};
OwnedMonsters g_owned{};
}  // namespace

void SetMonsterPrompt(const MonsterPrompt& p) {
    g_prompt = p;
    g_prompt.active = true;
    g_prompt.awaiting_target = false;
    g_prompt.chosen = -1;
}

void SetPromptAwaitingTarget(int chosen_skill) {
    g_prompt.awaiting_target = true;
    g_prompt.chosen = chosen_skill;
}

void ClearMonsterPrompt() {
    memset(&g_prompt, 0, sizeof(g_prompt));
    g_prompt.chosen = -1;
}

const MonsterPrompt& CurrentMonsterPrompt() { return g_prompt; }

void SetOwnedMonsters(const OwnedMonsters& m) { g_owned = m; }
const OwnedMonsters& CurrentOwnedMonsters() { return g_owned; }

}  // namespace ddc
