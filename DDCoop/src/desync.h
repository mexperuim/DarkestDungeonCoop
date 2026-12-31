#pragma once
#include <cstdint>

#include "net.h"

namespace ddc {

class ControllerTable;

// Desync detection.
//
// Two fights can agree on every decision -- actor, skill, targets, dice -- and still
// disagree on the OUTCOME. This compares results.
//
// After each decision the host sends a snapshot of every actor: rank, HP, stress, stun and
// state of mind. Each guest compares it with its own state at the same decision, reports
// every actor that differs, and takes the host's values.
//
// Deliberately NOT a checksum. A hash would say "something is wrong" and nothing
// else; this says "Junia is 12 HP here and 15 there", which is the difference
// between knowing there is a bug and knowing what it is. The whole message is
// under a hundred bytes at turn pace, so there is nothing to save by hashing.
//
// One direction only, host -> guest. The guest already realigns its RNG to the
// host, so the host is effectively authoritative; making both sides send would
// double the traffic to answer the same question twice.

// Fills a snapshot of the current battle from the controller table. Returns the
// number of actors recorded.
int CaptureSnapshot(const ControllerTable& table, uint32_t seq, SnapshotMsg* out);

// Host: send what we just produced. No-op unless connected and hosting.
void SendSnapshot(const ControllerTable& table, uint32_t seq);

// Guest: called when a snapshot arrives. Stored until this side reaches the same
// decision index, since the two machines execute a turn at slightly different
// wall-clock times.
void OnRemoteSnapshot(const void* payload, int len);

// Guest: compare against the stored snapshot for this decision index, if there
// is one. Logs every actor that differs and returns the number of mismatches.
int CompareSnapshot(const ControllerTable& table, uint32_t seq);

// How many decisions have been checked, and how many disagreed.
// The most recent snapshot the peer sent, for DISPLAY -- the guest's only live
// view of a fight it is not part of. Separate from the comparison ring, whose
// entries are consumed and recycled.
bool LastPeerSnapshot(SnapshotMsg* out);

unsigned long SnapshotsChecked();
unsigned long SnapshotMismatches();

} // namespace ddc
