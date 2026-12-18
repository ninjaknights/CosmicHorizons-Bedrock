#pragma once
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// Cosmic Horizons storms (StormType, StormLife, StormLayout, StormShape). No game types here;
// Tornado.h draws them.
namespace cosmos::storm {
enum class Kind { Twister, Tornado, Thunder };

// StormType: values per kind.
struct Type {
    int funnels;
    float width, height, speed; // Blocks, blocks, blocks a tick.
    int life;                   // Ticks between coming down and leaving.
    float flash, churn, damage;
    int scour, debris, bolts;
    float spin, pull, base;

    double foot() const { return width * base; }  // Funnel width at the ground.
    double core() const { return foot() * 1.1; } // Where the wind is strongest.
    float sink() const;
    float rip() const { return 0.4f + damage * 0.85f; } // Hardest block it rips.
    int peel() const { return 1 + int(damage + 0.5f); }  // Deepest it digs a column.
    double reach() const { return width * 2.4; }         // How far the pull reaches.
    double radius() const { return width * 3.2; }        // How far lightning strikes.
};
Type const& type(Kind kind);
constexpr int maxFunnels = 5;
constexpr int appearTicks = 960, leaveTicks = 400;
constexpr float touchdown = 0.995f;

// Thunder storms have three variants: five twisters, a tornado with two twisters, three tornadoes.
int rollVariant(float roll);
int funnelCount(Kind kind, int variant);
Kind funnelKind(Kind kind, int variant, int index);

// A stable random number from 0 to 1 for the same storm, funnel and salt.
float unit(int id, int index, int salt);

// StormLife: how far down a funnel reaches (1 on the ground), its body thickness and strength.
struct Life {
    float reach = 0, thin = 0, fade = 0;
    bool grounded() const { return reach >= touchdown; }
};
Life lifeAt(double tick, std::int64_t start, std::int64_t end, int id, int index, int total);

// StormLayout: where a funnel sits around the storm centre (x, z).
glm::dvec2 layout(int total, int index, double age, int id);

// StormShape: funnel radius at height fraction t (0 ground, 1 top).
float radius(Type const& type, float t, float reach, float body);

double smooth(double x);

// One funnel to draw (see Tornado.h). Its lean and the ground's colour come from StormVisual.
struct FunnelDraw {
    glm::dvec3 base{}, previous{}; // Ground point, now and a tick before.
    Kind kind = Kind::Twister;
    Life life{};
    glm::vec3 tint{1};
    float flash = 0;  // The storm's lightning glow chance.
    float strike = 0; // Light of a bolt close by.
    int seed = 0;
    float phase = 0; // Cosmic Horizons' Seed, which sets its noise and turn apart from the others'.
    double age = 0;  // Ticks since the storm formed.
    glm::dvec2 lean{0};
    glm::vec3 ground{0.34f, 0.29f, 0.24f};
    std::vector<std::pair<std::string, float>> palette; // Blocks around it (texture paths) and how common they are.
};
}
