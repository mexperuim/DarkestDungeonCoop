// skill_info.cpp -- monster skills described from the game's data files.
// See skill_info.h.

#include "skill_info.h"

#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "art.h"
#include "log.h"

namespace ddc {
namespace {

bool ReadAll(const std::string& path, std::string* out) {
    FILE* fp = nullptr;
    if (fopen_s(&fp, path.c_str(), "rb") != 0 || !fp) return false;
    char buf[65536];
    size_t n;
    out->clear();
    while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) out->append(buf, n);
    fclose(fp);
    return true;
}

std::string Root() { return std::string(ArtRoot() ? ArtRoot() : ""); }

// The value tokens after ".key", up to the next ".word" token. Quotes are kept
// as token boundaries: `.effect "Stun 1" "Push 1"` gives {"Stun 1", "Push 1"}.
std::vector<std::string> Tokens(const std::string& line, const char* key) {
    std::vector<std::string> out;
    const std::string want = std::string(".") + key;
    size_t at = 0;
    for (;;) {
        at = line.find(want, at);
        if (at == std::string::npos) return out;
        const size_t end = at + want.size();
        const bool starts = (at == 0 || line[at - 1] == ' ' || line[at - 1] == '\t');
        const bool ends = (end < line.size() && (line[end] == ' ' || line[end] == '\t'));
        if (starts && ends) { at = end; break; }
        at = end;
    }
    // Whitespace includes the '\r' every line of these files ends with. Skipping
    // only spaces and tabs left the scan standing on '\r', reading an empty token
    // and never moving -- the guest froze on the first frame of the panel.
    auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    size_t i = at;
    while (i < line.size()) {
        while (i < line.size() && space(line[i])) ++i;
        if (i >= line.size()) break;
        if (line[i] == '.' && i + 1 < line.size() && isalpha(static_cast<unsigned char>(line[i + 1]))) {
            break;                                               // next key
        }
        if (line[i] == '"') {
            const size_t close = line.find('"', i + 1);
            if (close == std::string::npos) break;
            out.push_back(line.substr(i + 1, close - i - 1));
            i = close + 1;
        } else {
            size_t j = i;
            while (j < line.size() && line[j] != ' ' && line[j] != '\t' && line[j] != '\r' &&
                   line[j] != '\n') ++j;
            if (j == i) { ++i; continue; }   // never stand still
            out.push_back(line.substr(i, j - i));
            i = j;
        }
    }
    return out;
}

float Percent(const std::string& s) { return static_cast<float>(atof(s.c_str())) / 100.0f; }

// --- the three files, each loaded once ---------------------------------------

std::map<std::string, std::string>& Names() {
    static std::map<std::string, std::string> names;
    static bool loaded = false;
    if (loaded) return names;
    loaded = true;
    std::string xml;
    if (!ReadAll(Root() + "\\localization\\miscellaneous.string_table.xml", &xml)) {
        Logf("skill info: no string table -- skill names stay as internal ids");
        return names;
    }
    // English only: the first language block. Every language carries the same
    // ids, so reading past it would overwrite English with the last language.
    size_t end = xml.find("</language>");
    if (end == std::string::npos) end = xml.size();
    const std::string prefix = "<entry id=\"str_monster_skill_";
    size_t at = 0;
    while ((at = xml.find(prefix, at)) != std::string::npos && at < end) {
        const size_t id_from = at + prefix.size();
        const size_t id_to = xml.find('"', id_from);
        const size_t text_from = xml.find("<![CDATA[", id_to);
        const size_t text_to = xml.find("]]>", text_from);
        if (id_to == std::string::npos || text_from == std::string::npos ||
            text_to == std::string::npos) break;
        names[xml.substr(id_from, id_to - id_from)] = xml.substr(text_from + 9, text_to - text_from - 9);
        at = text_to;
    }
    Logf("skill info: %zu monster skill names from the game's English string table",
         names.size());
    return names;
}

std::map<std::string, std::string>& Effects() {
    static std::map<std::string, std::string> effects;
    static bool loaded = false;
    if (loaded) return effects;
    loaded = true;
    std::string text;
    if (!ReadAll(Root() + "\\effects\\base.effects.darkest", &text)) return effects;
    size_t i = 0;
    while (i < text.size()) {
        size_t eol = text.find('\n', i);
        if (eol == std::string::npos) eol = text.size();
        const std::string line = text.substr(i, eol - i);
        if (line.compare(0, 7, "effect:") == 0) {
            const auto name = Tokens(line, "name");
            if (!name.empty()) effects[name[0]] = line;
        }
        i = eol + 1;
    }
    return effects;
}

// One effect line in the words a hero tooltip would use.
std::string Describe(const std::string& effect_name) {
    auto it = Effects().find(effect_name);
    if (it == Effects().end()) return effect_name;
    const std::string& e = it->second;
    auto one = [&](const char* key) -> std::string {
        const auto t = Tokens(e, key);
        return t.empty() ? std::string() : t[0];
    };
    std::string out;
    const std::string dur = one("duration");
    auto add = [&](const std::string& s) {
        if (s.empty()) return;
        if (!out.empty()) out += ", ";
        out += s;
    };
    if (!one("dotBleed").empty()) add("Bleed " + one("dotBleed") + (dur.empty() ? "" : " for " + dur + " rds"));
    if (!one("dotPoison").empty()) add("Blight " + one("dotPoison") + (dur.empty() ? "" : " for " + dur + " rds"));
    if (!one("stun").empty()) add("Stun");
    if (!one("push").empty()) add("Knockback " + one("push"));
    if (!one("pull").empty()) add("Pull " + one("pull"));
    if (!one("stress").empty()) add("+" + one("stress") + " Stress");
    if (!one("healstress").empty()) add("-" + one("healstress") + " Stress");
    if (!one("heal").empty()) add("Heal " + one("heal"));
    if (!one("tag").empty()) add("Mark");
    if (!one("summon_monsters").empty()) add("Summons");
    struct { const char* key; const char* label; } stats[] = {
        {"defense_rating_add", "DODGE"}, {"attack_rating_add", "ACC"},
        {"speed_rating_add", "SPD"},     {"protection_rating_add", "PROT"},
        {"crit_chance_add", "CRIT"},
    };
    for (const auto& st : stats) {
        const std::string v = one(st.key);
        if (v.empty()) continue;
        add(std::string(st.label) + " " + (v[0] == '-' ? "" : "+") + v);
    }
    if (out.empty()) out = effect_name;
    if (one("target") == "performer") out = "Self: " + out;
    const std::string chance = one("chance");
    if (!chance.empty() && chance != "100%") out += " (" + chance + ")";
    return out;
}

struct ClassSkills {
    std::map<std::string, std::string> lines;   // skill id -> its "skill:" line
};

const ClassSkills& SkillsOf(const std::string& class_id) {
    static std::map<std::string, ClassSkills> cache;
    auto it = cache.find(class_id);
    if (it != cache.end()) return it->second;
    ClassSkills& cs = cache[class_id];

    std::string base = class_id;
    const size_t us = base.rfind('_');
    if (us != std::string::npos && us + 2 == base.size()) base.resize(us);   // "_A"
    std::string text;
    const std::string path = Root() + "\\monsters\\" + base + "\\" + class_id + "\\" +
                             class_id + ".info.darkest";
    if (!ReadAll(path, &text)) {
        Logf("skill info: no data file for \"%s\" (a modded creature?) -- its skills keep "
             "their internal names", class_id.c_str());
        return cs;
    }
    size_t i = 0;
    while (i < text.size()) {
        size_t eol = text.find('\n', i);
        if (eol == std::string::npos) eol = text.size();
        const std::string line = text.substr(i, eol - i);
        if (line.compare(0, 6, "skill:") == 0) {
            const auto id = Tokens(line, "id");
            if (!id.empty()) cs.lines[id[0]] = line;
        }
        i = eol + 1;
    }
    return cs;
}

} // namespace

bool LookupMonsterSkill(const char* class_id, const char* skill_id, SkillInfo* out) {
    if (!out) return false;
    *out = SkillInfo{};
    if (!class_id || !class_id[0] || !skill_id || !skill_id[0]) return false;

    auto nm = Names().find(skill_id);
    if (nm != Names().end()) strncpy_s(out->name, nm->second.c_str(), _TRUNCATE);

    const ClassSkills& cs = SkillsOf(class_id);
    auto it = cs.lines.find(skill_id);
    if (it == cs.lines.end()) return out->name[0] != 0;
    const std::string& line = it->second;
    out->found = true;

    auto type = Tokens(line, "type");
    if (!type.empty()) strncpy_s(out->type, type[0].c_str(), _TRUNCATE);
    auto atk = Tokens(line, "atk");
    if (!atk.empty()) out->atk = Percent(atk[0]);
    auto dmg = Tokens(line, "dmg");
    if (dmg.size() >= 2) {
        out->dmg_lo = atoi(dmg[0].c_str());
        out->dmg_hi = atoi(dmg[1].c_str());
    }
    auto crit = Tokens(line, "crit");
    if (!crit.empty()) out->crit = Percent(crit[0]);
    auto target = Tokens(line, "target");
    out->target_all = !target.empty() && target[0].find('~') != std::string::npos;
    out->targets_allies = !target.empty() && target[0].find('@') != std::string::npos;
    if (!target.empty()) {
        for (char c : target[0]) if (c >= '1' && c <= '4') out->target_ranks |= 1u << (c - '1');
    }
    auto self_ok = Tokens(line, "self_target_valid");
    out->self_target_ok = self_ok.empty() || _stricmp(self_ok[0].c_str(), "false") != 0;

    for (const std::string& e : Tokens(line, "effect")) {
        if (out->effect_count >= kSkillInfoEffects) break;
        strncpy_s(out->effects[out->effect_count++], Describe(e).c_str(), _TRUNCATE);
    }
    return true;
}

} // namespace ddc
