#pragma once
#include <cstdint>

class Level;

namespace cosmos {
// Cosmic Horizons' flag (FlagBlock, FlagTopBlock, FlagBlockEntity): a two-block pole planted on the
// face it is placed against, in the 4x4 cell of that face that was clicked, turned to face whoever
// placed it, with a waving cloth (the cosmos:flag_cloth entity, see tools/build_packs.py). Using a
// banner on it puts the banner's colour on the cloth; sneaking with an empty hand takes it off.
bool installFlags();
void removeFlags();
// Per server tick: finishes flags placed the tick before and clears away broken ones.
void updateFlags(::Level& level, std::uint64_t tick);
void clearFlags();
}
