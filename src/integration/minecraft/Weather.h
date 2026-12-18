#pragma once
#include <glm/vec3.hpp>

#include <cstdint>
#include <string>
#include <vector>

class Level;
class Player;

namespace cosmos {
// Per server tick: meteor showers and crashes on bodies whose data has them.
void updateWeather(::Level& level, std::uint64_t tick);
void clearWeather();
// /meteors: start a shower or a crash around a player now. False where the body has no meteors.
bool startMeteors(::Player& player, bool crash);

// Meteors and shards in flight in a dimension, as of the last server tick (`tick`), with where each
// was a tick before so the renderer can move them smoothly.
struct MeteorDraw {
    glm::dvec3 previous, position, heading;
    int material = 0, tier = 1;
    float heat = 0;
};
struct ShardDraw {
    glm::dvec3 previous, position;
    int age = 0;
    double spin = 1;
};
struct WeatherDraw {
    std::uint64_t tick = 0;
    std::vector<MeteorDraw> meteors;
    std::vector<ShardDraw> shards;
};
WeatherDraw weatherDraw(std::string const& dimension);
}
