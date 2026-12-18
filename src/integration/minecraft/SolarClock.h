#pragma once
#include <cstdint>
#include <optional>

namespace cosmos {
// The local world's server tick count, published from the server thread every tick. Orbits and
// spin run on it, so the renderer and /planet read one clock (the client's copy of the server
// tick did not match it, which drew planets away from where /planet sent the player).
void publishServerTick(std::uint64_t tick);
void clearServerTick();
std::optional<std::uint64_t> serverTick(); // Empty until a local server has ticked.
}
