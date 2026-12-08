// monster_panel.cpp -- the guest's monster command panel. See monster_panel.h.
//
// LAYOUT IS IN THE GAME'S OWN UNITS. Darkest Dungeon lays its raid screen out on
// a 1920x1080 guide (scripts/layout/screen.raid.darkest: panel_top 720), so the
// panels here are placed in those units and scaled to the window, exactly as the
// engine scales its own. The positions were read off the host's screen at
// 1280x720, where the hero banner's frame starts 165 px in and 485 px down.
//
// WHY OUR OWN PANEL AND NOT THE ENGINE'S MONSTER SHEET. The engine's sheet is a
// hover tooltip. Pinning it works while a hero is choosing, but it is not drawn
// at all while the battle waits on a monster's turn -- which is exactly when the
// guest needs it. Measured by screenshot: the guest was being asked to command a
// Carrion Eater and the bottom of the screen was empty.

#include "monster_panel.h"
#include "ini_gate.h"
#include "seats.h"

#include <windows.h>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

#include "../../third_party/imgui/imgui.h"
#include "art.h"
#include "battle_probe.h"
#include "log.h"
#include "monster_control.h"
#include "monster_view.h"
#include "net.h"
#include "skill_info.h"

namespace ddc {
namespace {

ImFont* g_body = nullptr;
ImFont* g_title = nullptr;
bool g_drawn = false;
bool g_hovered = false;
unsigned g_viewing = 0;          // a monster the player clicked in the roster

constexpr ImU32 kTan    = IM_COL32(214, 190, 142, 255);
constexpr ImU32 kGrey   = IM_COL32(150, 142, 128, 255);
constexpr ImU32 kDim    = IM_COL32(95, 90, 82, 255);
constexpr ImU32 kRed    = IM_COL32(196, 44, 32, 255);
constexpr ImU32 kGold   = IM_COL32(222, 180, 90, 255);
constexpr ImU32 kWhite  = IM_COL32(236, 228, 214, 255);

// Guide units -> screen.
struct Frame {
    float ox, oy, s;
    ImVec2 P(float x, float y) const { return ImVec2(ox + x * s, oy + y * s); }
};

ImTextureID Tex(const Texture& t) {
    return reinterpret_cast<ImTextureID>(static_cast<intptr_t>(t.id));
}

void Art(ImDrawList* dl, const Frame& f, const char* path, float x, float y, float w, float h,
         ImU32 tint = IM_COL32_WHITE) {
    const Texture t = LoadTexture(path);
    if (t.ok()) {
        dl->AddImage(Tex(t), f.P(x, y), f.P(x + w, y + h), ImVec2(0, 0), ImVec2(1, 1), tint);
    } else {
        // The art is part of the game, so this should not happen -- but a
        // missing file must still leave a readable panel, not a hole.
        dl->AddRectFilled(f.P(x, y), f.P(x + w, y + h), IM_COL32(16, 14, 12, 235));
        dl->AddRect(f.P(x, y), f.P(x + w, y + h), IM_COL32(90, 78, 58, 255));
    }
}

enum Align { kLeft, kRight, kCentre };

void Text(ImDrawList* dl, ImFont* font, float px, ImVec2 at, ImU32 col, const char* s,
          Align align = kLeft) {
    if (!s || !s[0]) return;
    if (!font) font = ImGui::GetFont();
    const ImVec2 size = font->CalcTextSizeA(px, FLT_MAX, 0.0f, s);
    if (align == kRight) at.x -= size.x;
    if (align == kCentre) at.x -= size.x * 0.5f;
    dl->AddText(font, px, ImVec2(at.x + 1, at.y + 1), IM_COL32(0, 0, 0, 200), s);
    dl->AddText(font, px, at, col, s);
}

// Text that must stay inside a box: shrunk to fit (down to 60%), then cut with
// "..". Creature and skill names vary wildly in length -- "Swine Chopper" ran
// across the portrait, "Butcher Cut" and "Ball And Chain" over each other.
void FitText(ImDrawList* dl, ImFont* font, float px, ImVec2 at, ImU32 col, const char* s,
             float max_w, Align align = kLeft) {
    if (!s || !s[0]) return;
    if (!font) font = ImGui::GetFont();
    float size = px;
    while (size > px * 0.6f && font->CalcTextSizeA(size, FLT_MAX, 0.0f, s).x > max_w) {
        size -= px * 0.05f;
    }
    char buf[64] = {};
    strncpy_s(buf, s, _TRUNCATE);
    size_t n = strlen(buf);
    while (n > 2 && font->CalcTextSizeA(size, FLT_MAX, 0.0f, buf).x > max_w) {
        buf[--n] = 0;
        if (n > 2) { buf[n - 2] = '.'; buf[n - 1] = '.'; }
    }
    Text(dl, font, size, at, col, buf, align);
}

// "munch" -> "Munch", "bone_rattle" -> "Bone Rattle". Internal names are all the
// engine hands us; the localized ones live in its string tables.
void Pretty(const char* in, char* out, size_t cap) {
    size_t w = 0;
    bool up = true;
    for (const char* p = in; *p && w + 1 < cap; ++p) {
        char c = *p == '_' ? ' ' : *p;
        if (up && c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        up = (c == ' ');
        out[w++] = c;
    }
    out[w] = 0;
}

int LowestRank(unsigned mask) {
    for (int i = 0; i < 8; ++i) if (mask & (1u << i)) return i;
    return -1;
}

// WHICH SIDE A SKILL AIMS AT (2026-11-13, a hand test). A guard or a heal aims at
// the creature's OWN side (".target @4321" in its .info.darkest), but the panel only
// ever offered the heroes: the player clicked a hero card, that rank was applied on
// the monsters' side, and a Pelagic Guardian guarded itself -- a skill that may not
// (".self_target_valid False"). Picked as the LAST monster, the guard reached
// nobody: the game skipped the turn without a move, the host waited for one that
// never came, and the fight split. From the game's own files, as the tooltip reads
// them; a skill the files do not describe aims at the heroes, as before.
struct AimRule {
    bool allies = false;
    bool self_ok = true;
    unsigned ranks = 0;     // the ally ranks it reaches, from the file
};

AimRule AimOf(const ViewMonster& mon, const ViewSkill& sk) {
    AimRule a;
    SkillInfo info;
    if (LookupMonsterSkill(mon.id_name, sk.name, &info) && info.found) {
        a.allies = info.targets_allies;
        a.self_ok = info.self_target_ok;
        a.ranks = info.target_ranks;
    }
    return a;
}

bool IsCorpse(const ViewMonster& m) { return strstr(m.id_name, "corpse") != nullptr; }

// AN ALLY SKILL ALWAYS ASKS FOR ITS TARGET (2026-11-13, hand test 17:29). The game
// marks a guard as needing no target (Skill+0x3AF off), so clicking it handed the
// game "no target" in the same frame -- before the ally row could even show -- and
// the game guarded whoever it liked.
bool AsksForTarget(const ViewMonster& mon, const ViewSkill& sk) {
    return sk.needs_targets || AimOf(mon, sk).allies;
}

// Can `sk`, used by `mon`, aim at whoever stands at `rank` on the side it aims at?
bool Reaches(const MonsterViewData& view, const ViewMonster& mon, const ViewSkill& sk,
             int rank) {
    if (rank < 0 || rank > 3) return false;
    const AimRule a = AimOf(mon, sk);
    if (a.allies) {
        // The file's ranks: the game's own mask (Skill+0x3A8) is not filled for a
        // skill it marks as needing no target.
        const unsigned ranks = a.ranks ? a.ranks : sk.target_mask;
        if (ranks && !(ranks & (1u << rank))) return false;
        for (int i = 0; i < view.monster_count; ++i) {
            const ViewMonster& m = view.monsters[i];
            if (m.hp <= 0.0f || IsCorpse(m) || LowestRank(m.rank_mask) != rank) continue;
            return a.self_ok || m.guid != mon.guid;
        }
        return false;
    }
    if (sk.needs_targets && !(sk.target_mask & (1u << rank))) return false;
    for (int h = 0; h < view.hero_count; ++h) {
        if (view.heroes[h].alive && LowestRank(view.heroes[h].rank_mask) == rank) return true;
    }
    return false;
}

// Something in reach at all (a skill with no target always is).
bool ReachesAny(const MonsterViewData& view, const ViewMonster& mon, const ViewSkill& sk) {
    if (!AsksForTarget(mon, sk)) return true;
    for (int r = 0; r < 4; ++r) if (Reaches(view, mon, sk, r)) return true;
    return false;
}

void RankText(unsigned mask, char* out, size_t cap) {
    out[0] = 0;
    int w = 0;
    for (int b = 0; b < 4; ++b) {
        if (!(mask & (1u << b))) continue;
        w += snprintf(out + w, cap - static_cast<size_t>(w), "%s%d", w ? " " : "", b + 1);
    }
    if (!w) snprintf(out, cap, "-");
}

// --- portraits --------------------------------------------------------------
//
// Monsters ship no portrait, only Spine sprite sheets with a text .atlas naming
// every part. The earlier crop asked for "head" and got a Carrion Eater's victim's
// hair; the LARGEST part of a creature is its body, which reads as the creature.

struct Portrait {
    bool ok = false;
    Texture tex;
    ImVec2 uv0, uv1;
    float w = 0, h = 0;
};

Portrait PortraitFor(const char* id_name) {
    static std::map<std::string, Portrait> cache;
    const std::string key = id_name ? id_name : "";
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;

    Portrait p;
    char base[64] = {};
    strncpy_s(base, key.c_str(), _TRUNCATE);
    char* us = strrchr(base, '_');
    if (us && us[1] && !us[2]) *us = 0;                     // "carrion_eater_A"

    char atlas[MAX_PATH] = {}, png[MAX_PATH] = {};
    snprintf(atlas, sizeof(atlas), "%s\\monsters\\%s\\anim\\%s.sprite.combat.atlas",
             ArtRoot(), base, base);
    snprintf(png, sizeof(png), "monsters\\%s\\anim\\%s.sprite.combat.png", base, base);

    FILE* fp = nullptr;
    if (base[0] && fopen_s(&fp, atlas, "rb") == 0 && fp) {
        char line[256];
        bool rotated = false, in_region = false;
        int x = 0, y = 0, best_area = 0, bx = 0, by = 0, bw = 0, bh = 0;
        while (fgets(line, sizeof(line), fp)) {
            const bool indented = line[0] == ' ' || line[0] == '\t';
            if (!indented) {
                in_region = !strchr(line, ':') && line[0] != '\r' && line[0] != '\n';
                rotated = false;
                continue;
            }
            if (!in_region) continue;
            const char* q = line;
            while (*q == ' ' || *q == '\t') ++q;
            int a = 0, b = 0;
            if (strncmp(q, "rotate: true", 12) == 0) rotated = true;
            else if (sscanf_s(q, "xy: %d, %d", &a, &b) == 2) { x = a; y = b; }
            else if (sscanf_s(q, "size: %d, %d", &a, &b) == 2 && !rotated && a * b > best_area) {
                best_area = a * b;
                bx = x; by = y; bw = a; bh = b;
            }
        }
        fclose(fp);
        if (best_area > 0) {
            p.tex = LoadTexture(png);
            if (p.tex.ok()) {
                p.ok = true;
                p.uv0 = ImVec2(static_cast<float>(bx) / p.tex.w, static_cast<float>(by) / p.tex.h);
                p.uv1 = ImVec2(static_cast<float>(bx + bw) / p.tex.w,
                               static_cast<float>(by + bh) / p.tex.h);
                p.w = static_cast<float>(bw);
                p.h = static_cast<float>(bh);
            }
        }
    }
    cache[key] = p;
    return p;
}

// Fit a portrait inside a box, keeping its shape; an initial when there is none.
void DrawPortrait(ImDrawList* dl, const Frame& f, const ViewMonster& m, float x, float y,
                  float w, float h) {
    const Portrait p = PortraitFor(m.id_name);
    if (p.ok && p.w > 0 && p.h > 0) {
        const float k = (w / p.w < h / p.h) ? w / p.w : h / p.h;
        const float dw = p.w * k, dh = p.h * k;
        const float px = x + (w - dw) * 0.5f, py = y + (h - dh) * 0.5f;
        dl->AddImage(Tex(p.tex), f.P(px, py), f.P(px + dw, py + dh), p.uv0, p.uv1);
        return;
    }
    char initial[2] = {m.name[0] ? m.name[0] : '?', 0};
    Text(dl, g_title, h * 0.6f * f.s, f.P(x + w * 0.5f, y + h * 0.2f), kDim, initial, kCentre);
}

char SkillGlyph(const ViewSkill& sk, ImU32* tint) {
    if (_strnicmp(sk.category, "melee", 5) == 0)  { *tint = IM_COL32(150, 56, 44, 255); return 'M'; }
    if (_strnicmp(sk.category, "ranged", 6) == 0) { *tint = IM_COL32(60, 96, 140, 255); return 'R'; }
    *tint = IM_COL32(110, 98, 60, 255);
    return sk.category[0] ? static_cast<char>(toupper(sk.category[0])) : '?';
}

} // namespace

void MonsterPanelInitFonts() {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->AddFontDefault();          // first, so every other panel keeps its look
    char dir[MAX_PATH] = {};
    if (!GetWindowsDirectoryA(dir, MAX_PATH)) return;
    char path[MAX_PATH] = {};
    // A serif face, the nearest thing on every Windows machine to the game's own
    // lettering (which ships as bitmap fonts ImGui cannot load).
    snprintf(path, sizeof(path), "%s\\Fonts\\georgia.ttf", dir);
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) {
        g_body = io.Fonts->AddFontFromFileTTF(path, 20.0f);
    }
    snprintf(path, sizeof(path), "%s\\Fonts\\georgiab.ttf", dir);
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) {
        g_title = io.Fonts->AddFontFromFileTTF(path, 30.0f);
    }
    if (!g_title) g_title = g_body;
}

namespace {

// A VIRTUAL PLAYER for unattended tests ([diag] panel_autoplay=1; never shipped).
//
// Auto-battle hands monster turns to the engine and skips the question path
// entirely, so it cannot test anything about questions -- and clicking the
// panel from outside (scripted SDL clicks at pixel positions) proved unreliable.
// This answers from INSIDE the panel instead: after a human-ish pause it calls
// the very functions a click calls, with the panel's own rules for what is
// usable (legal from this rank AND something living in reach) and which hero
// cards are valid targets. Everything downstream -- the queue, the turn
// consuming it, the wire -- is exactly what a player's click drives.
int AutoplayMs() {
    static int ms = -2;
    if (ms == -2) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        ms = DdcIniInt("diag", "panel_autoplay", 0, ini) > 0
                 ? DdcIniInt("diag", "panel_autoplay_ms", 1200, ini)
                 : -1;
        if (ms >= 0) {
            Logf("panel autoplay ON -- a test player answers monster questions through "
                 "the panel after %dms (diag only)", ms);
        }
    }
    return ms;
}

void AutoplayTick(const MonsterViewData& view, const ViewMonster& mon, unsigned asking,
                  int chosen) {
    const int delay = AutoplayMs();
    if (delay < 0) return;
    static unsigned since_guid = 0;
    static DWORD since = 0;
    if (!asking || mon.guid != asking) {
        since_guid = 0;
        return;
    }
    if (since_guid != asking) {
        since_guid = asking;
        since = GetTickCount();
    }
    if (GetTickCount() - since < static_cast<DWORD>(delay)) return;

    auto reaches = [&](const ViewSkill& sk, int rank) { return Reaches(view, mon, sk, rank); };
    // DEVELOPER TEST ONLY ([diag] panel_autoplay_ally=1): prefer a skill aimed at the
    // creature's allies (a guard, a heal), and aim it at the LAST ally it can reach,
    // so a right answer cannot come from the game's own first choice.
    static int prefer_ally = -1;
    if (prefer_ally < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        prefer_ally = static_cast<int>(DdcIniInt("diag", "panel_autoplay_ally", 0, ini));
    }
    if (chosen < 0) {
        const int shown = mon.skill_count < 5 ? mon.skill_count : 5;
        if (prefer_ally > 0) {
            for (int k = 0; k < shown; ++k) {
                const ViewSkill& sk = mon.skills[k];
                if (!sk.legal || !AimOf(mon, sk).allies || !ReachesAny(view, mon, sk)) continue;
                Logf("panel autoplay: %s -- picking ally skill %d (test)", mon.name, k + 1);
                MonsterControlUiPickSkill(k);
                since = GetTickCount();
                return;
            }
        }
        for (int k = 0; k < shown; ++k) {
            const ViewSkill& sk = mon.skills[k];
            const bool reach_any = ReachesAny(view, mon, sk);
            if (!sk.legal || !reach_any) continue;
            Logf("panel autoplay: %s -- picking skill %d", mon.name, k + 1);
            if (MonsterControlUiPickSkill(k) && !AsksForTarget(mon, sk)) MonsterControlUiPickTarget(0);
            since = GetTickCount();            // a pause before the target, too
            return;
        }
        Logf("panel autoplay: %s -- nothing usable, letting the game choose", mon.name);
        MonsterControlUiLetGameChoose();
        return;
    }
    if (chosen >= mon.skill_count) return;
    const ViewSkill& sk = mon.skills[chosen];
    if (AimOf(mon, sk).allies) {
        for (int r = 3; r >= 0; --r) {                // the last ally it can reach
            if (!reaches(sk, r)) continue;
            Logf("panel autoplay: %s -- its ally at rank %d", mon.name, r + 1);
            MonsterControlUiPickTarget(r, true);
            return;
        }
        return;
    }
    for (int r = 0; r < 4; ++r) {
        if (!reaches(sk, r)) continue;
        Logf("panel autoplay: %s -- target rank %d", mon.name, r + 1);
        MonsterControlUiPickTarget(r);
        return;
    }
}

} // namespace

bool MonsterCommandPanelWantsMouse() { return g_drawn && g_hovered; }

void DrawMonsterCommandPanel() {
    g_drawn = false;
    g_hovered = false;
    if (!IControlMonsters() || !BattleIsLive()) return;
    const MonsterViewData& view = CurrentMonsterViewData();
    if (view.monster_count <= 0) return;

    const unsigned asking = MonsterControlAskingGuid();
    const int chosen = MonsterControlChosenSkill();

    // Which creature: the one being asked about, else the one the player picked
    // in the roster, else the first one still standing.
    int idx = -1;
    for (int m = 0; m < view.monster_count && idx < 0; ++m) {
        if (asking && view.monsters[m].guid == asking) idx = m;
    }
    for (int m = 0; m < view.monster_count && idx < 0; ++m) {
        if (g_viewing && view.monsters[m].guid == g_viewing) idx = m;
    }
    for (int m = 0; m < view.monster_count && idx < 0; ++m) {
        if (view.monsters[m].hp > 0.0f) idx = m;
    }
    if (idx < 0) idx = 0;
    const ViewMonster& mon = view.monsters[idx];
    const bool commanding = asking != 0 && mon.guid == asking;
    AutoplayTick(view, mon, asking, chosen);

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float sx = vp->Size.x / 1920.0f, sy = vp->Size.y / 1080.0f;
    const float s = sx < sy ? sx : sy;
    const Frame f{vp->Pos.x + (vp->Size.x - 1920.0f * s) * 0.5f,
                  vp->Pos.y + vp->Size.y - 1080.0f * s, s};

    // One borderless window over the bottom band: it owns the clicks there and
    // draws nothing of its own.
    ImGui::SetNextWindowPos(f.P(190.0f, 700.0f));
    ImGui::SetNextWindowSize(ImVec2(1510.0f * s, 380.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse |
        ImGuiWindowFlags_NoNav;
    if (!ImGui::Begin("##monster_command", nullptr, flags)) {
        ImGui::End();
        ImGui::PopStyleVar(2);
        return;
    }
    g_drawn = true;
    g_hovered = ImGui::IsWindowHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    int hover_skill = -1;

    // ---- banner: portrait, name, skills ------------------------------------
    // Can this monster do anything at all? When nothing it has is usable the
    // panel offers the game's own choice instead of a dead end.
    bool any_usable = false;
    for (int k = 0; k < mon.skill_count && !any_usable; ++k) {
        const ViewSkill& sk = mon.skills[k];
        if (sk.legal && ReachesAny(view, mon, sk)) any_usable = true;
    }

    const float bx = 206.0f, by = 727.0f;
    Art(dl, f, "panels\\panel_banner.png", bx, by, 754.0f, 136.0f);
    DrawPortrait(dl, f, mon, bx + 58.0f, by + 23.0f, 94.0f, 93.0f);
    FitText(dl, g_title, 32.0f * s, f.P(bx + 300.0f, by + 30.0f), kRed, mon.name,
            137.0f * s, kRight);
    Text(dl, g_body, 21.0f * s, f.P(bx + 300.0f, by + 66.0f), kGrey,
         mon.id_name[0] ? mon.id_name : "", kRight);

    static const float kSlot[5] = {352.0f, 427.0f, 503.0f, 578.0f, 655.0f};
    const int shown = mon.skill_count < 5 ? mon.skill_count : 5;
    for (int k = 0; k < shown; ++k) {
        const ViewSkill& sk = mon.skills[k];
        const float x0 = bx + kSlot[k] - 35.0f, y0 = by + 30.0f;
        ImU32 tint = 0;
        const char glyph = SkillGlyph(sk, &tint);
        // Usable means the engine's two rules: it can be used from where the
        // creature stands, AND something living is in reach. A skill that
        // reaches nobody never executes, so the other player would wait on a
        // decision that cannot come -- Ball and Chain (hits ranks 3-4) against
        // a party down to ranks 1-2 was offered, picked, and then dead-ended.
        // (Which side it reaches -- heroes, or this creature's allies -- is Reaches'.)
        const bool reach_any = ReachesAny(view, mon, sk);
        const bool usable = sk.legal && reach_any;
        const bool can_pick = commanding && usable && (chosen < 0 || chosen == k);

        dl->AddRectFilled(f.P(x0, y0), f.P(x0 + 70.0f, y0 + 70.0f),
                          usable ? tint : IM_COL32(40, 36, 32, 255));
        char g[2] = {glyph, 0};
        Text(dl, g_title, 34.0f * s, f.P(x0 + 35.0f, y0 + 8.0f),
             usable ? kWhite : kDim, g, kCentre);
        char label[48] = {};
        SkillInfo slot_info{};
        if (LookupMonsterSkill(mon.id_name, sk.name, &slot_info) && slot_info.name[0]) {
            strncpy_s(label, slot_info.name, _TRUNCATE);
        } else {
            Pretty(sk.name, label, sizeof(label));
        }
        FitText(dl, g_body, 16.0f * s, f.P(x0 + 35.0f, y0 + 50.0f),
                usable ? kTan : kDim, label, 68.0f * s, kCentre);
        if (!usable) {
            Art(dl, f, "shared\\character\\lockedskill.png", x0, y0, 70.0f, 70.0f,
                IM_COL32(255, 255, 255, 200));
        }

        ImGui::SetCursorScreenPos(f.P(x0, y0));
        ImGui::PushID(k);
        const bool clicked = ImGui::InvisibleButton("skill", ImVec2(70.0f * s, 70.0f * s));
        ImGui::PopID();
        const bool hot = ImGui::IsItemHovered();
        if (hot) hover_skill = k;
        if (chosen == k) {
            Art(dl, f, "panels\\icons_ability\\selected_ability.png", x0 - 20.0f, y0 - 20.0f,
                110.0f, 110.0f);
        } else if (hot && can_pick) {
            Art(dl, f, "panels\\icons_ability\\focused_ability.png", x0 - 20.0f, y0 - 20.0f,
                110.0f, 110.0f);
        }
        if (clicked && can_pick) {
            if (chosen == k) {
                MonsterControlCancelAsking();            // change your mind
            } else if (MonsterControlUiPickSkill(k) && !AsksForTarget(mon, sk)) {
                MonsterControlUiPickTarget(0);           // nothing to aim at
            }
        }
    }
    if (mon.skill_count > 5) {
        char more[16];
        snprintf(more, sizeof(more), "+%d", mon.skill_count - 5);
        Text(dl, g_body, 20.0f * s, f.P(bx + 712.0f, by + 110.0f), kGrey, more, kLeft);
    }

    // ---- hero-panel slot: health, rank, resistances, roster -----------------
    const float hx = 237.0f, hy = 856.0f;
    Art(dl, f, "panels\\panel_hero.png", hx, hy, 720.0f, 224.0f);
    {
        const float x0 = hx + 70.0f, y0 = hy + 13.0f, w = 168.0f, h = 21.0f;
        const float r = (mon.hp_max > 0.0f) ? mon.hp / mon.hp_max : 0.0f;
        dl->AddRectFilled(f.P(x0, y0), f.P(x0 + w, y0 + h), IM_COL32(30, 8, 6, 230));
        dl->AddRectFilled(f.P(x0, y0), f.P(x0 + w * (r < 0 ? 0 : r > 1 ? 1 : r), y0 + h),
                          IM_COL32(150, 24, 18, 255));
        char hp[32];
        if (mon.hp_max > 0.0f) snprintf(hp, sizeof(hp), "%.0f / %.0f", mon.hp, mon.hp_max);
        else snprintf(hp, sizeof(hp), "%.0f", mon.hp);
        Text(dl, g_body, 21.0f * s, f.P(x0 + w * 0.5f, y0 + 1.0f), kWhite, hp, kCentre);

        char ranks[16], line[40];
        RankText(mon.rank_mask, ranks, sizeof(ranks));
        snprintf(line, sizeof(line), "RANK %s", ranks);
        Text(dl, g_body, 21.0f * s, f.P(x0 + 4.0f, hy + 40.0f), kGrey, line);
    }
    {
        static const char* kResist[] = {"STUN", "BLIGHT", "BLEED", "DISEASE", nullptr, "MOVE"};
        float y = hy + 78.0f;
        for (int i = 0; i < 6; ++i) {
            if (!kResist[i]) continue;
            char v[16];
            snprintf(v, sizeof(v), "%.0f%%", mon.resist[i] * 100.0f);
            Text(dl, g_body, 20.0f * s, f.P(hx + 30.0f, y), kGrey, kResist[i]);
            Text(dl, g_body, 20.0f * s, f.P(hx + 200.0f, y), kTan, v, kRight);
            y += 26.0f;
        }
    }
    {
        // The four equipment boxes hold your monsters, so every one of them is a
        // glance away. Click one to look at it.
        static const float kBox[4] = {268.0f, 360.0f, 487.0f, 579.0f};
        const int n = view.monster_count < 4 ? view.monster_count : 4;
        for (int m = 0; m < n; ++m) {
            const ViewMonster& o = view.monsters[m];
            const float x0 = hx + kBox[m], y0 = hy + 52.0f;
            const bool dead = o.hp <= 0.0f;
            DrawPortrait(dl, f, o, x0 + 4.0f, y0 + 6.0f, 69.0f, 100.0f);
            char hp[16];
            snprintf(hp, sizeof(hp), dead ? "dead" : "%.0f hp", o.hp);
            Text(dl, g_body, 18.0f * s, f.P(x0 + 38.0f, y0 + 110.0f), dead ? kDim : kTan, hp,
                 kCentre);
            char nm[12] = {};
            strncpy_s(nm, o.name, _TRUNCATE);
            Text(dl, g_body, 15.0f * s, f.P(x0 + 38.0f, y0 + 128.0f), kGrey, nm, kCentre);
            if (m == idx) {
                dl->AddRect(f.P(x0, y0), f.P(x0 + 77.0f, y0 + 148.0f), kGold, 0.0f, 0,
                            2.0f * s);
            }
            ImGui::SetCursorScreenPos(f.P(x0, y0));
            ImGui::PushID(100 + m);
            if (ImGui::InvisibleButton("roster", ImVec2(77.0f * s, 148.0f * s))) {
                g_viewing = o.guid;
            }
            ImGui::PopID();
        }
    }

    // ---- monster-sheet slot: what the skill does, and who it can hit ---------
    const float mx = 975.0f, my = 712.0f;
    Art(dl, f, "panels\\panel_monster.png", mx, my, 702.0f, 368.0f);
    {
        char title[96];
        if (commanding) {
            snprintf(title, sizeof(title), chosen < 0 ? "%s: choose a skill"
                                                      : "%s: choose a target", mon.name);
        } else if (asking) {
            snprintf(title, sizeof(title), "Another of your monsters acts next");
        } else {
            snprintf(title, sizeof(title), "Waiting for your monsters' turn");
        }
        Text(dl, g_title, 30.0f * s, f.P(mx + 351.0f, my + 48.0f), kTan, title, kCentre);
    }
    {
        const int k = hover_skill >= 0 ? hover_skill : chosen;
        SkillInfo info{};
        const bool in_view = k >= 0 && k < mon.skill_count;
        const bool have = in_view && LookupMonsterSkill(mon.id_name, mon.skills[k].name, &info);
        if (in_view) {
            const ViewSkill& sk = mon.skills[k];
            char nm[48], from[16], hits[16], line[96];
            if (have && info.name[0]) strncpy_s(nm, info.name, _TRUNCATE);
            else Pretty(sk.name, nm, sizeof(nm));
            RankText(sk.launch_mask, from, sizeof(from));
            RankText(sk.target_mask, hits, sizeof(hits));
            FitText(dl, g_title, 25.0f * s, f.P(mx + 66.0f, my + 103.0f), kTan, nm, 275.0f * s);
            if (have && info.atk >= 0.0f && info.dmg_lo >= 0) {
                snprintf(line, sizeof(line), "%s    ACC %.0f    DMG %d-%d    CRIT %.0f%%",
                         sk.category, info.atk * 100.0f, info.dmg_lo, info.dmg_hi,
                         info.crit * 100.0f);
            } else {
                snprintf(line, sizeof(line), "%s", sk.category[0] ? sk.category : "skill");
            }
            FitText(dl, g_body, 17.0f * s, f.P(mx + 66.0f, my + 133.0f), kGrey, line, 275.0f * s);
            if (have && info.targets_allies) {
                snprintf(line, sizeof(line), "From rank %s    An ally%s", from,
                         info.self_target_ok ? "" : ", not itself");
            } else if (sk.needs_targets) {
                snprintf(line, sizeof(line), "From rank %s    Hits %s%s", from,
                         (have && info.target_all) ? "all of " : "", hits);
            } else {
                snprintf(line, sizeof(line), "From rank %s    no target", from);
            }
            FitText(dl, g_body, 17.0f * s, f.P(mx + 66.0f, my + 154.0f),
                    sk.legal ? kGrey : kRed, line, 275.0f * s);
        } else {
            Text(dl, g_body, 19.0f * s, f.P(mx + 70.0f, my + 120.0f), kDim,
                 "Point at a skill to see what it does");
        }

        // A button drawn in the panel's own colours rather than as an ImGui widget.
        auto button = [&](const char* id, const char* label, float x0, float y0, float w,
                          float h) {
            ImGui::SetCursorScreenPos(f.P(x0, y0));
            const bool clicked = ImGui::InvisibleButton(id, ImVec2(w * s, h * s));
            const bool hot = ImGui::IsItemHovered();
            dl->AddRectFilled(f.P(x0, y0), f.P(x0 + w, y0 + h), IM_COL32(40, 12, 10, 235));
            dl->AddRect(f.P(x0, y0), f.P(x0 + w, y0 + h), hot ? kGold : IM_COL32(120, 96, 60, 255),
                        0.0f, 0, 2.0f * s);
            FitText(dl, g_body, 19.0f * s, f.P(x0 + w * 0.5f, y0 + h * 0.5f - 11.0f),
                    hot ? kWhite : kTan, label, (w - 10.0f) * s, kCentre);
            return clicked;
        };
        // PASS is always there on a monster's turn: sometimes the right move is to
        // do nothing, and when nothing is usable it is the obvious one.
        if (commanding && chosen < 0 && any_usable) {
            if (button("pass_small", "Pass turn", mx + 560.0f, my + 312.0f, 110.0f, 34.0f)) {
                MonsterControlUiPass();
            }
        }
        if (commanding && !any_usable) {
            if (button("pass_turn", "Pass turn", mx + 395.0f, my + 110.0f, 120.0f, 44.0f)) {
                MonsterControlUiPass();
            }
            if (button("let_game", "Let the game choose", mx + 525.0f, my + 110.0f, 130.0f, 44.0f)) {
                MonsterControlUiLetGameChoose();
            }
            Text(dl, g_body, 19.0f * s, f.P(mx + 525.0f, my + 164.0f), kGrey,
                 "Nothing it has can be used right now.", kCentre);
        } else if (have && info.effect_count > 0) {
            // What the skill does, in the words a hero tooltip uses.
            float y = my + 106.0f;
            for (int e = 0; e < info.effect_count && e < 4; ++e) {
                FitText(dl, g_body, 17.0f * s, f.P(mx + 372.0f, y), kTan, info.effects[e],
                        272.0f * s);
                y += 19.0f;
            }
        } else {
            const char* hint = !commanding ? "The heroes are acting. Your turn will come."
                               : chosen < 0 ? "Click a skill on the left."
                               : (chosen < mon.skill_count && AimOf(mon, mon.skills[chosen]).allies)
                                            ? "Click an ally below. Click the skill again to change it."
                                            : "Click a hero below. Click the skill again to change it.";
            Text(dl, g_body, 19.0f * s, f.P(mx + 505.0f, my + 132.0f), kGrey, hint, kCentre);
        }
    }
    // AN ALLY SKILL AIMS AT THIS SIDE: the row shows the monsters, rank 1 to 4, and
    // only the ones the skill can reach light up (not itself, where the skill may
    // not aim at itself; never a corpse).
    const bool ally_row = commanding && chosen >= 0 && chosen < mon.skill_count &&
                          AimOf(mon, mon.skills[chosen]).allies;
    {
        unsigned mask = 0;
        if (ally_row) {
            for (int r = 0; r < 4; ++r) if (Reaches(view, mon, mon.skills[chosen], r)) mask |= 1u << r;
        }
        MonsterControlSetAllyTargets(mask);
    }
    Text(dl, g_body, 19.0f * s, f.P(mx + 351.0f, my + 193.0f), kDim,
         ally_row ? "ITS ALLIES" : "THE PARTY", kCentre);
    if (ally_row) {
        const ViewSkill& sk = mon.skills[chosen];
        const float cw = 140.0f, ch = 72.0f, gap = 6.0f, x_start = mx + 72.0f, y0 = my + 232.0f;
        for (int slot = 0; slot < 4; ++slot) {
            const int rank = slot;                       // the monsters' rank 1 nearest the party
            const ViewMonster* ally = nullptr;
            for (int i = 0; i < view.monster_count; ++i) {
                const ViewMonster& m = view.monsters[i];
                if (m.hp > 0.0f && !IsCorpse(m) && LowestRank(m.rank_mask) == rank) ally = &m;
            }
            const float x0 = x_start + slot * (cw + gap);
            const bool reach = ally && Reaches(view, mon, sk, rank);
            Art(dl, f, reach ? "panels\\panel_monster_indicator_valid.png"
                             : "panels\\panel_monster_indicator_invalid.png",
                x0, y0, cw, ch, IM_COL32(255, 255, 255, 255));
            char rk[16];
            snprintf(rk, sizeof(rk), "RANK %d", rank + 1);
            Text(dl, g_body, 15.0f * s, f.P(x0 + 70.0f, y0 + 6.0f), kDim, rk, kCentre);
            if (ally) {
                char nm[24] = {};
                strncpy_s(nm, ally->guid == mon.guid ? "(itself)" : ally->name, _TRUNCATE);
                Text(dl, g_body, 20.0f * s, f.P(x0 + 70.0f, y0 + 22.0f),
                     reach ? kWhite : kTan, nm, kCentre);
                char st[40];
                snprintf(st, sizeof(st), "HP %.0f / %.0f", ally->hp, ally->hp_max);
                Text(dl, g_body, 16.0f * s, f.P(x0 + 70.0f, y0 + 46.0f), kGrey, st, kCentre);
            }
            ImGui::SetCursorScreenPos(f.P(x0, y0));
            ImGui::PushID(300 + slot);
            const bool clicked = ImGui::InvisibleButton("ally", ImVec2(cw * s, ch * s));
            ImGui::PopID();
            if (reach && ImGui::IsItemHovered()) {
                dl->AddRect(f.P(x0, y0), f.P(x0 + cw, y0 + ch), kGold, 0.0f, 0, 2.0f * s);
            }
            if (clicked && reach) MonsterControlUiPickTarget(rank, true);
        }
    } else {
        // Heroes in screen order: rank 4 on the left, rank 1 nearest the monsters.
        const float cw = 140.0f, ch = 72.0f, gap = 6.0f, x_start = mx + 72.0f, y0 = my + 232.0f;
        for (int slot = 0; slot < 4; ++slot) {
            const int rank = 3 - slot;
            const ViewHero* hero = nullptr;
            for (int h = 0; h < view.hero_count; ++h) {
                if (LowestRank(view.heroes[h].rank_mask) == rank) hero = &view.heroes[h];
            }
            const float x0 = x_start + slot * (cw + gap);
            const bool picking = commanding && chosen >= 0 && chosen < mon.skill_count;
            const ViewSkill* sk = picking ? &mon.skills[chosen] : nullptr;
            const bool reach = hero && hero->alive && sk && Reaches(view, mon, *sk, rank);
            Art(dl, f, reach ? "panels\\panel_monster_indicator_valid.png"
                             : "panels\\panel_monster_indicator_invalid.png",
                x0, y0, cw, ch, picking ? IM_COL32(255, 255, 255, 255)
                                        : IM_COL32(255, 255, 255, 110));
            char rk[16];
            snprintf(rk, sizeof(rk), "RANK %d", rank + 1);
            Text(dl, g_body, 15.0f * s, f.P(x0 + 70.0f, y0 + 6.0f), kDim, rk, kCentre);
            if (hero) {
                char nm[20] = {};
                strncpy_s(nm, hero->name, _TRUNCATE);
                Text(dl, g_body, 20.0f * s, f.P(x0 + 70.0f, y0 + 22.0f),
                     hero->alive ? (reach ? kWhite : kTan) : kDim, nm, kCentre);
                char st[40];
                if (!hero->alive) snprintf(st, sizeof(st), "dead");
                else if (hero->hp <= 0.0f) snprintf(st, sizeof(st), "DEATH'S DOOR  ST %.0f", hero->stress);
                else snprintf(st, sizeof(st), "HP %.0f  ST %.0f", hero->hp, hero->stress);
                Text(dl, g_body, 16.0f * s, f.P(x0 + 70.0f, y0 + 46.0f), kGrey, st, kCentre);
            }
            ImGui::SetCursorScreenPos(f.P(x0, y0));
            ImGui::PushID(200 + slot);
            const bool clicked = ImGui::InvisibleButton("target", ImVec2(cw * s, ch * s));
            ImGui::PopID();
            if (reach && ImGui::IsItemHovered()) {
                dl->AddRect(f.P(x0, y0), f.P(x0 + cw, y0 + ch), kGold, 0.0f, 0, 2.0f * s);
            }
            if (clicked && reach) MonsterControlUiPickTarget(rank);
        }
    }

    ImGui::End();
    ImGui::PopStyleVar(2);
}

} // namespace ddc
