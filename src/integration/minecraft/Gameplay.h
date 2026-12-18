#pragma once
#include <cstdint>
#include <string>

class Level;

namespace cosmos {
// Hooks for how things behave on Cosmic Horizons bodies: gravity, falling, items.
bool installGameplay();
void removeGameplay();

// Per server tick: marshmallows roasting over campfires.
void updateItems(::Level& level);

// Per server tick: no air without a full space suit (Anoxia) and burning inside stars (Scorched).
void updateSurvival(::Level& level, std::uint64_t tick);

// Per server tick: thrown steel balls that come to rest drop back as items; black hole grenades
// open their black hole.
void updateThrown(::Level& level, std::uint64_t tick);

// Gravity on a dimension, times the overworld's (1 where Cosmic Horizons gives none).
double dimensionGravity(std::string const& dimension);
}
