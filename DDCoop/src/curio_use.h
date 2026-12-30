#pragma once

namespace ddc {

class Resolver;
// The host uses a curio for a hero of its choosing, by the engine's own route
// (curio_use.cpp). So far only a developer test drives it.
bool InstallCurioUse(const Resolver& res);

} // namespace ddc
