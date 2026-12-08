// desync.cpp -- compare battle OUTCOMES between the two machines.

#include "battle_probe.h"
#include "guid_map.h"
#include "desync.h"

#include <windows.h>
#include <cstring>
#include <string.h>

#include "controller.h"
#include "dd_offsets.h"
#include "log.h"
#include "net.h"

namespace ddc {
namespace {

template <typename T>
bool SafeRead(uintptr_t addr, T* out) {
    if (!addr || IsBadReadPtr(reinterpret_cast<void*>(addr), sizeof(T))) return false;
    __try {
        *out = *reinterpret_cast<volatile T*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Snapshots keyed by decision index, from BOTH sides.
//
// The first version kept only the peer's latest snapshot and compared it if the
// sequence happened to match at the moment this side finished that decision. So
// a snapshot that arrived a moment late was silently dropped -- and the detector
// stayed quiet through a decision #1 that had diverged in skill, targets AND
// RNG. A detector that only works when the timing is lucky is worse than none,
// because its silence gets believed.
//
// Both sides' snapshots are now retained and compared whichever arrives second.
constexpr int kRing = 16;

struct Slot {
    uint32_t seq;
    bool     have_mine;
    bool     have_theirs;
    bool     compared;
    SnapshotMsg mine;
    SnapshotMsg theirs;
};
Slot g_ring[kRing] = {};

Slot* SlotFor(uint32_t seq) {
    Slot& s = g_ring[seq % kRing];
    if (s.seq != seq) {          // recycled: this index is a new decision now
        s.seq = seq;
        s.have_mine = s.have_theirs = s.compared = false;
    }
    return &s;
}

SnapshotMsg g_last_peer{};
bool g_have_last_peer = false;

unsigned long g_checked = 0;
unsigned long g_mismatched = 0;

// HP is compared as raw float BITS, not as a number within a tolerance.
//
// In lockstep the two machines run identical arithmetic on identical inputs, so
// the results should be bit-identical. Allowing a tolerance would hide exactly
// the small early divergence that grows into a visibly different battle -- the
// point is to catch it on the turn it happens, not once someone notices.
uint32_t HpBits(uintptr_t actor) {
    float hp = 0.0f;
    if (!SafeRead(actor + off::kActor_CurrentHp, &hp)) return 0;
    uint32_t bits = 0;
    memcpy(&bits, &hp, sizeof(bits));
    return bits;
}

float BitsToHp(uint32_t bits) {
    float f = 0.0f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

// Stress, read the same way. Hero+0x12FC, the float the save calls "m_Stress"
// (trinket_sync.cpp uses the same offset for the out-of-fight sync).
constexpr ptrdiff_t kHero_Stress = 0x12FC;
// "stunned" in the actor save block, serialized right after current_hp (0x1038).
constexpr ptrdiff_t kActor_Stunned = 0x1090;
// Mental state, from the engine's own asserts (Actor::SetPendingAffliction).
constexpr ptrdiff_t kHero_MindTrait         = 0x124C;
constexpr ptrdiff_t kHero_Affliction        = 0x1250;
constexpr ptrdiff_t kHero_Virtue            = 0x1254;
constexpr ptrdiff_t kHero_PendingAffliction = 0x1258;
constexpr ptrdiff_t kHero_PendingVirtue     = 0x125C;

int32_t ReadI32(uintptr_t at) {
    int32_t v = 0;
    if (!SafeRead(at, &v)) return 0;
    return v;
}

uint32_t StressBits(uintptr_t actor) {
    float s = 0.0f;
    if (!SafeRead(actor + kHero_Stress, &s)) return 0;
    uint32_t bits = 0;
    memcpy(&bits, &s, sizeof(bits));
    return bits;
}

int CompareStored(Slot& slot) {
    if (slot.compared || !slot.have_mine || !slot.have_theirs) return 0;
    slot.compared = true;
    ++g_checked;

    const uint32_t seq = slot.seq;
    const SnapshotMsg& mine = slot.mine;
    const SnapshotMsg& peer = slot.theirs;

    int bad = 0;
    for (int i = 0; i < peer.count; ++i) {
        const SnapshotActor& theirs = peer.actors[i];

        const SnapshotActor* ours = nullptr;
        for (int k = 0; k < mine.count; ++k) {
            // The host's snapshot is in the host's numbering; ours is not.
            if (mine.actors[k].guid == FromWireGuid(theirs.guid)) { ours = &mine.actors[k]; break; }
        }
        if (!ours) {
            ++bad;
            Logf("DESYNC @%u: guid=%u exists on the host but NOT here", seq, theirs.guid);
            continue;
        }
        // MENTAL STATE IS A DESYNC, NOT A DETAIL. Stress is dealt all through a
        // fight and was only synced between fights, so the two sides drifted --
        // and at 100 the hero becomes afflicted or virtuous, which changes both
        // their stats (the one-point damage and heal gaps) and how they act.
        // Corrected by VALUE rather than by delta: what matters is that both
        // sides cross the threshold on the same turn, and the host decides when.
        if (ours->is_hero && ours->stress_bits != theirs.stress_bits) {
            const float s_ours = BitsToHp(ours->stress_bits);
            const float s_theirs = BitsToHp(theirs.stress_bits);
            if (CurrentRole() == Role::Guest) {
                const ActorSlot* live = BattleControllers().ByGuid(ours->guid);
                if (live) {
                    __try {
                        *reinterpret_cast<volatile float*>(live->actor + kHero_Stress) = s_theirs;
                        Logf("DESYNC @%u: corrected guid=%u stress %.1f -> %.1f (the host's "
                             "is authoritative)", seq, ours->guid, s_ours, s_theirs);
                    } __except (EXCEPTION_EXECUTE_HANDLER) {}
                }
            } else {
                Logf("DESYNC @%u: guid=%u stress here=%.1f there=%.1f", seq, theirs.guid,
                     s_ours, s_theirs);
            }
        }

        // STUN, for heroes and monsters alike. Adopted from the host by value:
        // whether an actor skips its next turn is not something two machines can
        // be allowed to disagree about (see NEXT-SESSION, the Carrion Eater turn
        // one side skipped).
        if (ours->stun_bits != theirs.stun_bits) {
            ++bad;
            const float t_ours = BitsToHp(ours->stun_bits);
            const float t_theirs = BitsToHp(theirs.stun_bits);
            if (CurrentRole() == Role::Guest) {
                const ActorSlot* live = BattleControllers().ByGuid(ours->guid);
                if (live) {
                    __try {
                        *reinterpret_cast<volatile float*>(live->actor + kActor_Stunned) = t_theirs;
                        Logf("DESYNC @%u: corrected guid=%u stunned %.0f -> %.0f (the host's "
                             "is authoritative)", seq, ours->guid, t_ours, t_theirs);
                    } __except (EXCEPTION_EXECUTE_HANDLER) {}
                }
            } else {
                Logf("DESYNC @%u: guid=%u stunned here=%.0f there=%.0f", seq, theirs.guid,
                     t_ours, t_theirs);
            }
        }

        // The affliction itself, not just the stress that triggered it. Adopted
        // whole from the host: the guest must never keep its own roll, or the
        // two heroes act differently for the rest of the fight.
        if (ours->is_hero &&
            (ours->affliction != theirs.affliction || ours->virtue != theirs.virtue ||
             ours->pending_affliction != theirs.pending_affliction ||
             ours->pending_virtue != theirs.pending_virtue ||
             ours->mind_trait != theirs.mind_trait)) {
            if (CurrentRole() == Role::Guest) {
                const ActorSlot* live = BattleControllers().ByGuid(ours->guid);
                if (live) {
                    const ptrdiff_t at[5] = {kHero_MindTrait, kHero_Affliction, kHero_Virtue,
                                             kHero_PendingAffliction, kHero_PendingVirtue};
                    const int32_t want[5] = {theirs.mind_trait, theirs.affliction,
                                             theirs.virtue, theirs.pending_affliction,
                                             theirs.pending_virtue};
                    __try {
                        for (int f = 0; f < 5; ++f) {
                            *reinterpret_cast<volatile int32_t*>(live->actor + at[f]) = want[f];
                        }
                        Logf("DESYNC @%u: corrected guid=%u mental state to the host's "
                             "(affliction %d -> %d, virtue %d -> %d, trait %d -> %d). Both "
                             "sides roll their own resolve check, so the results differ",
                             seq, ours->guid, ours->affliction, theirs.affliction,
                             ours->virtue, theirs.virtue, ours->mind_trait, theirs.mind_trait);
                    } __except (EXCEPTION_EXECUTE_HANDLER) {}
                }
            } else {
                Logf("DESYNC @%u: guid=%u affliction here=%d there=%d, virtue here=%d "
                     "there=%d", seq, theirs.guid, ours->affliction, theirs.affliction,
                     ours->virtue, theirs.virtue);
            }
        }

        if (ours->hp_bits != theirs.hp_bits || ours->rank_mask != theirs.rank_mask) {
            ++bad;
            // THE HOST'S HP IS THE TRUTH. Decisions and rolls agree, yet damage
            // and heals came out one point apart -- stat modifiers the guest does
            // not share (a curio buff, the light, a riposte). Reporting it only
            // let it compound: 3 of 9 decisions in one fight, 12 of 18 in the
            // next. The gap is corrected on the guest where both sides agree the
            // actor is alive. By DELTA, not by value: this snapshot is late, and
            // the live number may already include the next hit.
            const float h_ours = BitsToHp(ours->hp_bits);
            const float h_theirs = BitsToHp(theirs.hp_bits);
            if (CurrentRole() == Role::Guest && h_ours > 0.0f && h_theirs > 0.0f &&
                ours->hp_bits != theirs.hp_bits) {
                const ActorSlot* live = BattleControllers().ByGuid(ours->guid);
                float now = 0.0f;
                if (live && SafeRead(live->actor + off::kActor_CurrentHp, &now) && now > 0.0f) {
                    const float fixed = now + (h_theirs - h_ours);
                    if (fixed > 0.0f) {
                        __try {
                            *reinterpret_cast<volatile float*>(live->actor + off::kActor_CurrentHp) = fixed;
                            Logf("DESYNC @%u: corrected guid=%u hp %.1f -> %.1f (the host's is "
                                 "authoritative)", seq, ours->guid, now, fixed);
                        } __except (EXCEPTION_EXECUTE_HANDLER) {}
                    }
                }
            }
            Logf("DESYNC @%u: guid=%u  hp here=%.1f there=%.1f  rank here=0x%X there=0x%X",
                 seq, theirs.guid,
                 BitsToHp(ours->hp_bits), BitsToHp(theirs.hp_bits),
                 ours->rank_mask, theirs.rank_mask);
        }
    }

    // An actor present here and not on the host is just as much a divergence.
    for (int k = 0; k < mine.count; ++k) {
        bool found = false;
        for (int i = 0; i < peer.count; ++i) {
            // Same translation as above, the other way round: without it every
            // renumbered monster was reported missing from the host.
            if (peer.actors[i].guid == ToWireGuid(mine.actors[k].guid)) { found = true; break; }
        }
        if (!found) {
            ++bad;
            Logf("DESYNC @%u: guid=%u exists here but NOT on the host",
                 seq, mine.actors[k].guid);
            // THE HOST'S DEATHS ARE THE TRUTH. A riposte killed a Bone Arbalist on
            // the host and not here; the fight ended there and went on here with
            // a lone Arbalist. HP 0 hands it to the engine's own death check at the
            // next turn boundary. Never the acting actor, and never a hero -- a
            // hero missing from the host's list means something else is wrong.
            if (CurrentRole() == Role::Guest) {
                const ActorSlot* live = BattleControllers().ByGuid(mine.actors[k].guid);
                const ActorSlot* acting = BattleControllers().Current(CurrentBattle());
                float now = 0.0f;
                if (live && !live->is_hero && live != acting &&
                    SafeRead(live->actor + off::kActor_CurrentHp, &now) && now > 0.0f) {
                    __try {
                        *reinterpret_cast<volatile float*>(live->actor + off::kActor_CurrentHp) = 0.0f;
                        Logf("DESYNC @%u: guid=%u is dead on the host -- HP %.1f -> 0 here "
                             "(the host's is authoritative)", seq, mine.actors[k].guid, now);
                    } __except (EXCEPTION_EXECUTE_HANDLER) {}
                }
            }
        }
    }

    if (bad > 0) {
        ++g_mismatched;
        Logf("DESYNC @%u: %d actor(s) differ -- the battles have parted "
             "(%lu of %lu decisions checked have disagreed)",
             seq, bad, g_mismatched, g_checked);
    }
    return bad;
}

} // namespace

int CaptureSnapshot(const ControllerTable& table, uint32_t seq, SnapshotMsg* out) {
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    out->seq = seq;

    int n = 0;
    for (int i = 0; i < table.count() && n < kMaxSnapshotActors; ++i) {
        const ActorSlot& c = table.slots()[i];
        if (!c.actor || !c.guid) continue;
        out->actors[n].guid = c.guid;
        out->actors[n].rank_mask = static_cast<uint16_t>(c.rank_mask);
        out->actors[n].is_hero = c.is_hero ? 1 : 0;
        out->actors[n].hp_bits = HpBits(c.actor);
        out->actors[n].stress_bits = c.is_hero ? StressBits(c.actor) : 0;
        {
            float st = 0.0f;
            if (SafeRead(c.actor + kActor_Stunned, &st)) {
                memcpy(&out->actors[n].stun_bits, &st, sizeof(st));
            }
        }
        out->actors[n].affliction = c.is_hero ? ReadI32(c.actor + kHero_Affliction) : 0;
        out->actors[n].virtue = c.is_hero ? ReadI32(c.actor + kHero_Virtue) : 0;
        out->actors[n].pending_affliction =
            c.is_hero ? ReadI32(c.actor + kHero_PendingAffliction) : 0;
        out->actors[n].pending_virtue = c.is_hero ? ReadI32(c.actor + kHero_PendingVirtue) : 0;
        out->actors[n].mind_trait = c.is_hero ? ReadI32(c.actor + kHero_MindTrait) : 0;
        strncpy_s(out->actors[n].name, sizeof(out->actors[n].name),
                  c.name[0] ? c.name : "?", _TRUNCATE);
        // A HERO'S MIND CHANGING IS WORTH A LINE ON BOTH SIDES: without it a
        // resolve check that came out the same on both machines leaves no trace,
        // and "no DESYNC line" cannot tell "same result" from "no check at all".
        if (c.is_hero) {
            struct Mind { uint32_t guid; int32_t v[5]; };
            static Mind seen[16] = {};
            const SnapshotActor& a = out->actors[n];
            const int32_t now[5] = {a.affliction, a.virtue, a.pending_affliction,
                                    a.pending_virtue, a.mind_trait};
            Mind* m = nullptr;
            for (Mind& s : seen) if (s.guid == c.guid) { m = &s; break; }
            if (!m) for (Mind& s : seen) if (!s.guid) { m = &s; m->guid = c.guid; break; }
            if (m && memcmp(m->v, now, sizeof(now)) != 0) {
                memcpy(m->v, now, sizeof(now));
                Logf("mind: %s (guid=%u) affliction %d, virtue %d, pending %d/%d, trait %d "
                     "-- stress %.0f", a.name, c.guid, now[0], now[1], now[2], now[3], now[4],
                     BitsToHp(a.stress_bits));
            }
        }
        ++n;
    }
    out->count = static_cast<uint8_t>(n);
    return n;
}

void SendSnapshot(const ControllerTable& table, uint32_t seq) {
    if (CurrentRole() != Role::Host || !NetPeerConnected()) return;
    SnapshotMsg m{};
    if (CaptureSnapshot(table, seq, &m) <= 0) return;
    SendStateSnapshot(m);
}

void OnRemoteSnapshot(const void* payload, int len) {
    if (!payload || len < static_cast<int>(sizeof(SnapshotMsg) -
                                           sizeof(SnapshotActor) * kMaxSnapshotActors)) {
        return;
    }
    SnapshotMsg m{};
    const size_t n = (len > static_cast<int>(sizeof(m))) ? sizeof(m)
                                                        : static_cast<size_t>(len);
    memcpy(&m, payload, n);
    if (m.count > kMaxSnapshotActors) m.count = kMaxSnapshotActors;

    // Keep the newest for the overlay, whatever the comparison does with it.
    //
    // The guest watches fights it is not in: the host's snapshot is the only
    // live picture it has of what is happening. That is a display concern, not a
    // detection one, so it is recorded separately rather than being fished out
    // of the comparison ring -- entries there are consumed and recycled.
    g_last_peer = m;
    g_have_last_peer = true;

    Slot* slot = SlotFor(m.seq);
    slot->theirs = m;
    slot->have_theirs = true;
    // A snapshot that lands after our fight has ended compares against actors
    // the engine has already freed (read as hp 353955424), and reports a
    // "parted" battle that never was.
    if (!BattleIsLive()) return;
    if (slot->have_mine) CompareStored(*slot);   // ours was already here
}

int CompareSnapshot(const ControllerTable& table, uint32_t seq) {
    // Record ours regardless of whether theirs has arrived. The peer runs a turn
    // at a slightly different wall-clock moment, so either can be first.
    Slot* slot = SlotFor(seq);
    CaptureSnapshot(table, seq, &slot->mine);
    slot->have_mine = true;
    if (!slot->have_theirs) return 0;            // compared when theirs lands
    return CompareStored(*slot);
}

bool LastPeerSnapshot(SnapshotMsg* out) {
    if (!g_have_last_peer || !out) return false;
    *out = g_last_peer;
    return true;
}

unsigned long SnapshotsChecked() { return g_checked; }
unsigned long SnapshotMismatches() { return g_mismatched; }

} // namespace ddc
