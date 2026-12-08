#pragma once

namespace ddc {

class Resolver;

// Hooks the game's assert dialog handler so asserts are logged and skipped
// instead of blocking on a key press. For unattended test runs only -- leave it
// off when doing real work, so the engine can still tell you something broke.
bool InstallAssertSkip(const Resolver& res);

unsigned long AssertsSkipped();

} // namespace ddc
