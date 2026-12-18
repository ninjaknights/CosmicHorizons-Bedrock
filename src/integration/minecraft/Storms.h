#pragma once
#include "weather/Storm.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

class Level;
class Player;

namespace cosmos {
// Cosmic Horizons storms (CosmosStormManager, StormEntity, StormImpact, StormRipper), run on the
// server every tick: bodies whose data has storms roll for one every `timer` ticks near a player.
// Funnels pull and fling what is around them, hurt at the core, rip soft blocks off the ground
// and, in thunder storms, bring lightning.
void updateStorms(::Level& level, std::uint64_t tick);
void clearStorms();

// /storm: starts one near a player now. Nothing where the body has no storms.
bool startStorm(::Player& player, storm::Kind kind);
int stopStorms(::Player& player);

// Funnels to draw in a dimension (the local server's storms), as of the given server tick.
struct StormDraw {
    std::uint64_t tick = 0;
    std::vector<storm::FunnelDraw> funnels;
};
StormDraw stormFunnels(std::string const& dimension);
}
