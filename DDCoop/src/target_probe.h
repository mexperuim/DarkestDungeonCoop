#pragma once

namespace ddc {

class Resolver;
class ControllerTable;

// Hooks the monster brain's target selector and logs the std::vector of targets
// it returns, resolving the elements against the controller table. Read-only:
// confirms the element type before anything writes through this seam.
bool InstallTargetProbe(const Resolver& res, const ControllerTable& table,
                        int force_target);

} // namespace ddc
