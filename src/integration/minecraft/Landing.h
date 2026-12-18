#pragma once
#include <cstdint>

class Level;

namespace cosmos {
// Cosmic Horizons travel between space and planets, run on the server every tick:
// flying into a body that has its own dimension lands the player there (at height 925 above the
// world origin), and climbing above that dimension's horizon (y 1000) returns them to space just
// outside the body, on the side facing its star.
void updateLanding(Level& level, std::uint64_t tick);

// Forgets per-player cooldowns (leaving a world).
void clearLanding();
}
