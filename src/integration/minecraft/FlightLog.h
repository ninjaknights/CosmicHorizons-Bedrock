#pragma once
#include <string>

namespace cosmos {
// A record of every flight, to find out afterwards what went wrong: data/flight.csv in the mod's
// folder, started anew with each game (the last one is kept as flight-last.csv).
// Rows: S, one a server tick; C, the pilot's picture about 20 times a second; E, events.
void logFlight(std::string const& row);
}
