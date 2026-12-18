#include "flight/ShipFlight.h"

#include <glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <utility>

namespace cosmos::flight {
namespace {
constexpr double degree = std::numbers::pi / 180;

// AdvancedController
constexpr double pitchRateMax = 2.6, yawRateMax = 1.7, rollRateMax = 4.0; // Degrees a tick.
constexpr double grip = 0.045, spaceDrag = 0.992;
constexpr double reverseStep = 0.05, superRise = 0.1, superFall = 0.05, superThrust = 2.6, superSpeed = 0.48;
constexpr double turnFlipTicks = 8, turnSpinTicks = 24, turnBurstTicks = 10, turnDrag = 0.95, turnRetro = 2;
constexpr double landingStep = 0.024, alignStep = 0.03, faceFollow = 0.06, landingReady = 0.99, landingArrived = 0.5;
constexpr double landingPull = 0.02, pullFullDepth = 1200, pullEdge = 0.5, landingLift = 0.045, escapeDrift = 0.015;
constexpr double landingDrag = 0.975, landingMaxSpeed = 1, landingMaxTangent = 0.9;
constexpr int pullGraceTicks = 100, arrivalTicksFull = 30, landingCooldownTicks = 100, requestCooldown = 60;
// FlightMath
constexpr double headingMin = 0.3, tiltLimit = 25, tiltResponse = 0.12, rateRelease = 0.3, rateResponse = 0.4;
constexpr double throttleRise = 0.16, throttleFall = 0.25;
// SteelShip's blueprint, and a ship nobody flies.
constexpr double thrustAcceleration = 0.055, maxSpaceSpeed = 2.8, spaceIdleDrag = 0.985, planetIdleDrag = 0.9;

double clamp01(double v) { return std::clamp(v, 0.0, 1.0); }
double smooth(double t) { return t * t * (3 - 2 * t); }
double fade(double from, double to, double v) { return smooth(clamp01((v - from) / (to - from))); }
double lerp(double t, double a, double b) { return a + (b - a) * t; }
Quat turnX(double radians) { return glm::angleAxis(radians, Vec(1, 0, 0)); }
Quat turnY(double radians) { return glm::angleAxis(radians, Vec(0, 1, 0)); }
Quat turnZ(double radians) { return glm::angleAxis(radians, Vec(0, 0, 1)); }

double approachRate(double current, double target) {
    const double next = current + (target - current) * (target == 0 ? rateRelease : rateResponse);
    return std::abs(target - next) < 0.001 ? target : next;
}
double approachThrottle(double current, double target) {
    const double next = current + (target - current) * (target > current ? throttleRise : throttleFall);
    return std::abs(target - next) < 0.001 ? target : next;
}
double tilt(double current, double axis) {
    const double target = std::clamp(axis, -1.0, 1.0) * tiltLimit;
    const double next = current + (target - current) * tiltResponse;
    return std::abs(target - next) < 0.01 ? target : next;
}
std::optional<Vec> tangent(Vec vector, Vec normal) {
    const double length = glm::length(vector);
    if (length < 1e-4) return std::nullopt;
    const Vec flat = vector - normal * glm::dot(vector, normal);
    const double flatLength = glm::length(flat);
    if (flatLength / length < headingMin) return std::nullopt;
    return flat / flatLength;
}
Quat frame(Vec up, Vec heading) {
    const Vec right = glm::normalize(glm::cross(heading, up)), back = glm::normalize(glm::cross(right, up));
    return glm::normalize(glm::quat_cast(glm::dmat3(right, up, back)));
}
Quat rotationTo(Vec from, Vec to) {
    from = glm::normalize(from), to = glm::normalize(to);
    const double d = glm::dot(from, to);
    if (d < -0.999999) {
        Vec side = glm::cross(Vec(1, 0, 0), from);
        if (glm::dot(side, side) < 1e-6) side = glm::cross(Vec(0, 1, 0), from);
        return glm::angleAxis(std::numbers::pi, glm::normalize(side));
    }
    const Vec c = glm::cross(from, to);
    return glm::normalize(Quat(1 + d, c.x, c.y, c.z));
}
double brakeStrength(double speed) { return smooth(clamp01((speed - 0.25) / (1.2 - 0.25))); }
}

// ---- Input ---------------------------------------------------------------------------------------
void Stick::look(double yawDegrees, double pitchDegrees) { pendingRoll -= yawDegrees, pendingPitch -= pitchDegrees; }
void Stick::advance() {
    const auto step = [](double stick, double& pending) {
        const double next = std::clamp(stick * 0.3 + pending * 0.15, -1.0, 1.0);
        pending = 0;
        return std::abs(next) < 0.01 ? 0.0 : next;
    };
    stickRoll = step(stickRoll, pendingRoll), stickPitch = step(stickPitch, pendingPitch);
}
static double shaped(double stick) {
    const double size = std::abs(stick);
    return size <= 0.06 ? 0 : std::copysign(std::pow((size - 0.06) / (1 - 0.06), 1.4), stick);
}
double Stick::roll() const { return shaped(stickRoll); }
double Stick::pitch() const { return shaped(stickPitch); }

Axes axes(Keys const& keys, Stick const& stick, bool space, bool landing) {
    const auto blend = [](double key, double stick) { return std::clamp(stick + key * (1 - std::min(std::abs(stick), 1.0)), -1.0, 1.0); };
    double pitch = double(keys.up) - double(keys.down);
    if (landing) pitch = -pitch;
    const double side = double(keys.left) - double(keys.right);
    Axes out;
    out.pitch = blend(pitch, stick.pitch());
    out.roll = landing ? side : stick.roll();
    out.yaw = landing ? stick.roll() : side;
    out.throttle = keys.throttle;
    out.brake = space && keys.brake;
    out.boost = space && keys.sprint && keys.throttle;
    return out;
}

// ---- Planets -------------------------------------------------------------------------------------
double Planet::approach() const { return entry() + std::min(entry() * 0.05, 120.0); }
double Planet::arrivalHeight() const { return std::max(horizon - 75, horizon * 0.5); }
double Planet::landing() const { return surface() + std::max(escape() - surface(), 0.0) * arrivalHeight() / horizon; }
double Planet::reach(Vec point) const {
    const Vec local = glm::abs(glm::transpose(rotation) * (point - center));
    return std::max({local.x, local.y, local.z});
}

Face faceOf(Planet const& planet, Vec point, std::optional<Face> held) {
    const Vec local = glm::transpose(planet.rotation) * (point - planet.center);
    int axis = 0;
    for (int i = 1; i < 3; ++i)
        if (std::abs(local[i]) > std::abs(local[axis])) axis = i;
    // The old face stays until another axis is about a tenth bigger.
    if (held) {
        const double kept = local[held->axis] * held->sign;
        if (kept > 0 && kept >= std::abs(local[axis]) * 0.9) return *held;
    }
    return {axis, local[axis] >= 0 ? 1 : -1};
}
Vec normalOf(Planet const& planet, Face face) { return planet.rotation[face.axis] * double(face.sign); }
Quat alignment(Planet const& planet, Vec point, std::optional<Face> held) {
    const auto face = faceOf(planet, point, held);
    const Vec normal = normalOf(planet, face), along = planet.rotation[(face.axis + 1) % 3];
    return glm::normalize(glm::quat_cast(glm::transpose(glm::dmat3(along, normal, glm::cross(along, normal)))));
}
Quat spaceAlignment(Vec toSun) { return rotationTo(Vec(0, 1, 0), toSun); }

// ---- Collision -----------------------------------------------------------------------------------
namespace {
constexpr double skin = 1e-3, maxBoxPush = 0.5, edgeBias = 1.2, maxPush = 0.75;
constexpr int faceTests = 6, slidePasses = 4, pushPasses = 16, settlePasses = 3;
constexpr double endless = std::numeric_limits<double>::infinity();

struct Contact {
    double time;
    Vec normal;
};

struct OrientedBox {
    Vec center{}, half{};
    std::array<Vec, 3> axis{};
    std::array<Vec, 15> tests{};
    std::array<double, 15> radii{};
    int count = 0;

    OrientedBox(Vec position, Quat const& rotation, HullBox const& box) : center(position + rotation * box.center), half(box.half) {
        axis = {rotation * Vec(1, 0, 0), rotation * Vec(0, 1, 0), rotation * Vec(0, 0, 1)};
        const std::array<Vec, 3> world{Vec(1, 0, 0), Vec(0, 1, 0), Vec(0, 0, 1)};
        for (const auto& a : axis) add(a);
        for (const auto& a : world) add(a);
        for (const auto& w : world)
            for (const auto& a : axis) add(glm::cross(w, a));
    }
    void add(Vec test) {
        const double length = glm::length(test);
        if (length < 1e-4) return;
        test /= length;
        double radius = 0;
        for (int i = 0; i < 3; ++i) radius += half[i] * std::abs(glm::dot(axis[i], test));
        tests[count] = test, radii[count++] = radius;
    }
    Vec reach() const {
        Vec extent(0);
        for (int i = 0; i < 3; ++i) extent += glm::abs(axis[i]) * half[i];
        return extent;
    }

    std::optional<Contact> sweep(Box const& box, Vec offset, Vec motion) const {
        const Vec relative = (box.low + box.high) * 0.5 - center - offset, other = (box.high - box.low) * 0.5;
        double enter = -endless, exit = endless, enterSpeed = 0, minDepth = endless, depthSide = 0;
        int enterAxis = -1, depthAxis = -1;
        for (int i = 0; i < count; ++i) {
            const double distance = glm::dot(relative, tests[i]), radius = radii[i] + glm::dot(other, glm::abs(tests[i]));
            const double speed = glm::dot(motion, tests[i]), depth = radius - std::abs(distance);
            const double rank = i < faceTests ? depth : depth * edgeBias;
            if (rank < minDepth) minDepth = rank, depthAxis = i, depthSide = distance;
            if (std::abs(speed) < 1e-12) {
                if (depth <= 0) return std::nullopt;
                continue;
            }
            const double first = (distance - radius) / speed, second = (distance + radius) / speed;
            const double low = std::min(first, second), high = std::max(first, second);
            if (low > enter) enter = low, enterAxis = i, enterSpeed = speed;
            exit = std::min(exit, high);
            if (enter >= exit) return std::nullopt;
        }
        if (exit <= 0 || enter > 1 || enterAxis < 0) return std::nullopt;
        if (enter >= 0) {
            Vec normal = tests[enterAxis] * (enterSpeed > 0 ? -1.0 : 1.0);
            if (enterAxis >= faceTests) {
                // An edge against an edge: lean on the world axis nearest to it, if that stops us.
                int dominant = 0;
                for (int i = 1; i < 3; ++i)
                    if (std::abs(normal[i]) > std::abs(normal[dominant])) dominant = i;
                Vec flat(0);
                flat[dominant] = normal[dominant] < 0 ? -1 : 1;
                if (glm::dot(motion, flat) < 0) normal = flat;
            }
            return Contact{enter, normal};
        }
        const Vec normal = tests[depthAxis] * (depthSide > 0 ? -1.0 : 1.0);
        if (glm::dot(motion, normal) >= 0) return std::nullopt;
        return Contact{0, normal};
    }

    Vec slide(std::vector<Box> const& obstacles, Vec motion) const {
        Vec offset(0), remaining = motion;
        bool stopped = false;
        std::optional<Contact> previous;
        for (int pass = 0; pass < slidePasses; ++pass) {
            if (glm::dot(remaining, remaining) < 1e-14) break;
            std::optional<Contact> contact;
            for (const auto& box : obstacles)
                if (const auto hit = sweep(box, offset, remaining); hit && (!contact || hit->time < contact->time)) contact = hit;
            if (!contact) {
                offset += remaining;
                break;
            }
            stopped = true;
            const double speed = -glm::dot(remaining, contact->normal);
            const double advance = speed > 0 ? std::max(0.0, contact->time - skin / speed) : contact->time;
            offset += remaining * advance;
            remaining *= 1 - advance;
            const double into = glm::dot(remaining, contact->normal);
            if (into < 0) {
                const Vec crease = previous ? glm::cross(previous->normal, contact->normal) : Vec(0);
                const double length = glm::length(crease);
                if (length >= 0.3) remaining = crease / length * glm::dot(remaining, crease / length);
                else remaining -= contact->normal * into;
            }
            if (glm::dot(remaining, motion) < 0) remaining = Vec(0);
            previous = contact;
        }
        if (!stopped) return motion;
        for (int i = 0; i < 3; ++i)
            if (std::abs(offset[i] - motion[i]) < 1e-9) offset[i] = motion[i];
        return offset;
    }

    std::optional<Vec> separate(Box const& box, Vec offset) const {
        const Vec relative = (box.low + box.high) * 0.5 - center - offset, other = (box.high - box.low) * 0.5;
        double minRank = endless, minDepth = 0, side = 0;
        int best = 0;
        for (int i = 0; i < count; ++i) {
            const double distance = glm::dot(relative, tests[i]);
            const double depth = radii[i] + glm::dot(other, glm::abs(tests[i])) - std::abs(distance);
            if (depth <= 0) return std::nullopt;
            const double rank = i < faceTests ? depth : depth * edgeBias;
            if (rank < minRank) minRank = rank, minDepth = depth, best = i, side = distance;
        }
        return tests[best] * ((minDepth + skin) * (side > 0 ? -1.0 : 1.0));
    }
    Vec pushOut(std::vector<Box> const& obstacles) const {
        Vec push(0);
        for (int pass = 0; pass < pushPasses; ++pass) {
            bool moved = false;
            for (const auto& box : obstacles)
                if (const auto step = separate(box, push)) push += *step, moved = true;
            if (!moved) break;
        }
        const double length = glm::length(push);
        return length > maxBoxPush ? push * (maxBoxPush / length) : push;
    }
};

std::vector<OrientedBox> boxesOf(Vec position, Quat rotation, double landingLevel) {
    rotation = glm::normalize(rotation);
    std::vector<OrientedBox> boxes;
    for (const auto& box : hull(landingLevel)) boxes.emplace_back(position, rotation, box);
    return boxes;
}
std::vector<Box> blocksNear(std::vector<OrientedBox> const& boxes, double margin, Obstacles const& obstacles) {
    if (!obstacles) return {};
    Vec low(endless), high(-endless);
    for (const auto& b : boxes) low = glm::min(low, b.center - b.reach()), high = glm::max(high, b.center + b.reach());
    return obstacles(low - margin, high + margin);
}
}

std::vector<HullBox> const& hull(double landingLevel) {
    const auto boxes = [](Vec body, Vec bodyHalf, Vec pod, Vec podHalf) {
        return std::vector<HullBox>{{body * modelScale, bodyHalf * modelScale},
                                    {pod * modelScale, podHalf * modelScale},
                                    {Vec(-pod.x, pod.y, pod.z) * modelScale, podHalf * modelScale}};
    };
    static const auto flying = boxes({0, .90625, 0}, {.625, .71875, .75}, {1.03125, .5, 0}, {.40625, .5, 1.5});
    static const auto landed = boxes({0, 1.19, 0}, {.625, .97, .6}, {1.03125, 1.19, 0}, {.40625, 1.19, .5});
    return landingLevel >= 0.5 ? landed : flying;
}

Vec collide(Vec position, Quat rotation, double landingLevel, Vec motion, Obstacles const& obstacles) {
    if (motion == Vec(0)) return motion;
    const auto boxes = boxesOf(position, rotation, landingLevel);
    const auto blocks = blocksNear(boxes, glm::length(motion) + 0.01, obstacles);
    if (blocks.empty()) return motion;
    for (int pass = 0; pass < settlePasses; ++pass) {
        const Vec before = motion;
        for (const auto& box : boxes) motion = box.slide(blocks, motion);
        if (motion == before) break;
    }
    return motion;
}
Vec depenetrate(Vec position, Quat rotation, double landingLevel, Obstacles const& obstacles) {
    const auto blocks = blocksNear(boxesOf(position, rotation, landingLevel), 1, obstacles);
    Vec total(0);
    if (blocks.empty()) return total;
    for (int pass = 0; pass < settlePasses; ++pass) {
        bool moved = false;
        for (const auto& box : hull(landingLevel)) {
            const Vec push = OrientedBox(position + total, glm::normalize(rotation), box).pushOut(blocks);
            if (push != Vec(0)) total += push, moved = true;
        }
        if (!moved) break;
    }
    const double length = glm::length(total);
    return length > maxPush ? total * (maxPush / length) : total;
}
bool blocked(Vec position, Quat rotation, double landingLevel, Obstacles const& obstacles) {
    const auto boxes = boxesOf(position, rotation, landingLevel);
    const auto blocks = blocksNear(boxes, 0.01, obstacles);
    for (const auto& box : boxes)
        for (const auto& block : blocks)
            if (box.separate(block, Vec(0))) return true;
    return false;
}

// ---- The controller ------------------------------------------------------------------------------
void Ship::step(World const& world, Axes const& axes, bool piloted) {
    const Vec before = position;
    const Quat rotationBefore = rotation;
    if (piloted) {
        pitchRate = approachRate(pitchRate, axes.pitch * pitchRateMax);
        yawRate = approachRate(yawRate, axes.yaw * yawRateMax);
        rollRate = approachRate(rollRate, axes.roll * rollRateMax);
        throttleLevel = approachThrottle(throttleLevel, transforming() ? 0 : axes.throttle);
        if (turnStage != Turn::None) {
            advanceTurn();
        } else {
            advanceLanding(world);
            if (landingEngaged) {
                flyLanding(world, axes);
            } else {
                advanceReverse(world.space, axes);
                advanceBoost(world.space, axes);
                turnHull(world);
                propel();
            }
        }
    } else {
        idle(world);
    }
    move(world);
    advancePose(axes, piloted, before, rotationBefore);
}

void Ship::move(World const& world) {
    const Vec allowed = collide(position, rotation, landingLevel, velocity, world.obstacles);
    position += allowed;
    // Entity.move: what a block stopped is gone.
    for (int i = 0; i < 3; ++i)
        if (std::abs(allowed[i] - velocity[i]) > 1e-7) velocity[i] = 0;
    position += depenetrate(position, rotation, landingLevel, world.obstacles);
}

void Ship::idle(World const& world) {
    pitchRate = yawRate = rollRate = throttleLevel = reverseLevel = boostLevel = 0;
    reverseOpening = reverseWanted = reverseSpent = burstPending = landingBased = false;
    turnStage = Turn::None;
    turnTicks = turnFlipFrom = landingBlend = landingPitch = landingRoll = carrySpeed = 0;
    arrivalTicks = 0;
    if (world.space) {
        velocity *= spaceIdleDrag;
    } else {
        velocity = {velocity.x * planetIdleDrag, velocity.y - 0.04 * world.gravity, velocity.z * planetIdleDrag};
        landingLevel = 1;
    }
}

void Ship::settle() { landingLevel = 1; }

bool Ship::startTurn(World const& world, bool piloted) {
    if (turnStage != Turn::None || landingEngaged || landingLevel > 0 || !piloted || !world.space) return false;
    turnStage = Turn::Spin;
    turnTicks = 0;
    turnFlipFrom = reverseLevel;
    turnStart = rotation;
    return true;
}

void Ship::advanceTurn() {
    pitchRate = yawRate = rollRate = 0;
    boostLevel = std::max(0.0, boostLevel - superFall);
    ++turnTicks;
    if (turnStage == Turn::Spin) {
        velocity *= turnDrag;
        const double progress = clamp01(turnTicks / turnSpinTicks), flipEnd = turnFlipTicks / turnSpinTicks;
        const double pitch = smooth(clamp01((progress - flipEnd) / (1 - flipEnd))), roll = smooth(progress);
        const double reverse = progress < flipEnd ? lerp(progress / flipEnd, turnFlipFrom, 1) : 1 - (progress - flipEnd) / (1 - flipEnd);
        rotation = glm::normalize(turnStart * turnX(std::numbers::pi * pitch) * turnZ(std::numbers::pi * roll));
        reverseLevel = clamp01(reverse);
        if (progress >= 1) {
            turnStage = Turn::Burst;
            turnTicks = 0;
            burstPending = true;
            throttleLevel = 1;
            reverseLevel = 0;
            reverseOpening = false;
        }
        return;
    }
    velocity += rotation * Vec(0, 0, -1) * (thrustAcceleration * turnRetro * throttleLevel);
    throttleLevel = approachThrottle(throttleLevel, 0);
    if (turnTicks >= turnBurstTicks) {
        turnStage = Turn::None;
        turnTicks = 0;
        reverseSpent = true;
    }
}

void Ship::advanceLanding(World const& world) {
    if (landingCooldown > 0) --landingCooldown;
    const int planet = world.space && world.planet ? world.planet->id : -1;
    if (planet != facePlanet) facePlanet = planet, landingFace.reset();
    if (landingLocked && planet < 0) landingLocked = false;
    if (!world.space && !landingEngaged) landingEngaged = true, landingBased = false;
    if (!landingEngaged) {
        landingTicks = 0;
        landingLevel = std::max(0.0, landingLevel - landingStep);
        if (planet >= 0 && landingCooldown == 0) landingEngaged = true, landingBased = false;
        return;
    }
    if (world.space && planet < 0) {
        landingEngaged = landingBased = false;
        landingCooldown = landingCooldownTicks;
        landingTicks = 0;
        return;
    }
    ++landingTicks;
    landingLevel = std::min(1.0, landingLevel + landingStep);
}

void Ship::flyLanding(World const& world, Axes const& axes) {
    Vec normal(0, 1, 0);
    if (world.space && world.planet) {
        landingFace = faceOf(*world.planet, position, landingFace);
        normal = normalOf(*world.planet, *landingFace);
    }
    if (landingBased) followSurface(normal);
    else beginLanding(normal, world.space);
    landingBlend = std::min(1.0, landingBlend + alignStep);
    reverseOpening = reverseWanted = reverseSpent = false;
    reverseLevel = std::max(0.0, reverseLevel - reverseStep);
    boostLevel = std::max(0.0, boostLevel - superFall);
    landingBase = landingBase * turnY(yawRate * degree);
    landingPitch = tilt(landingPitch, axes.pitch);
    landingRoll = tilt(landingRoll, axes.roll);
    orient(world);
    drift(world, normal);
    requestLanding(world);
}

void Ship::beginLanding(Vec normal, bool space) {
    const Vec forward = rotation * Vec(0, 0, -1), up = rotation * Vec(0, 1, 0);
    const bool arriving = landingLevel > landingArrived;
    std::optional<Vec> heading;
    if (arriving) heading = tangent(forward, normal);
    if (!heading && glm::dot(velocity, velocity) > 0.0025) heading = tangent(velocity, normal);
    if (!heading) heading = tangent(forward, normal);
    if (!heading) heading = tangent(up, normal);
    if (!heading) heading = glm::normalize(glm::cross(normal, std::abs(normal.y) < 0.9 ? Vec(0, 1, 0) : Vec(1, 0, 0)));
    landingBase = frame(normal, *heading);
    landingFrom = rotation;
    landingBlend = arriving ? 1 : 0;
    landingPitch = landingRoll = 0;
    landingBased = true;
    if (arriving) {
        // carryTilt: keep how it leans.
        const glm::dmat3 lean = glm::mat3_cast(glm::inverse(landingBase) * rotation);
        landingRoll = std::clamp(std::atan2(-lean[1][0], lean[0][0]) / degree, -tiltLimit, tiltLimit);
        landingPitch = std::clamp(std::atan2(-lean[2][1], lean[2][2]) / degree, -tiltLimit, tiltLimit);
        arrivalRadial = space ? 0.3 : -0.15;
        arrivalTicks = arrivalTicksFull;
    }
}

void Ship::followSurface(Vec normal) {
    const Vec up = landingBase * Vec(0, 1, 0);
    const Vec apart = up - normal;
    if (glm::dot(apart, apart) < 1e-10) return;
    const double angle = std::acos(std::clamp(glm::dot(up, normal), -1.0, 1.0));
    Quat step = rotationTo(up, normal);
    if (angle > faceFollow) step = glm::slerp(Quat(1, 0, 0, 0), step, faceFollow / angle);
    landingBase = glm::normalize(step * landingBase);
}

void Ship::orient(World const& world) {
    const Quat target = glm::normalize(landingBase * turnX(landingPitch * degree) * turnZ(landingRoll * degree));
    const Quat next = landingBlend >= 1 ? target : glm::normalize(glm::slerp(landingFrom, target, smooth(landingBlend)));
    if (blocked(position, next, landingLevel, world.obstacles) && !blocked(position, rotation, landingLevel, world.obstacles)) return;
    rotation = next;
}

namespace {
double pullDepth(Planet const& planet) { return std::max(planet.approach() - planet.landing(), 1.0); }
double pullBoost(double inward, double depth) { return 1 + (std::clamp(depth / 4000, 1.0, 4.0) - 1) * std::sin(std::numbers::pi * inward); }
double pullInward(Planet const& planet, Vec at) { return clamp01((planet.approach() - planet.reach(at)) / pullDepth(planet)); }
double pullScale(Planet const& planet, Vec at) {
    const double inward = pullInward(planet, at), depth = pullDepth(planet);
    return std::clamp(depth / pullFullDepth, 0.6, 1.0) * (pullEdge + (1 - pullEdge) * inward) * pullBoost(inward, depth);
}
}

void Ship::drift(World const& world, Vec normal) {
    const bool space = world.space && world.planet;
    double pull, thrust, drag, fallDrag, limit;
    if (space) {
        const double grace = smooth(clamp01(double(landingTicks) / pullGraceTicks));
        pull = landingLocked ? -escapeDrift : landingPull * smooth(landingLevel) * pullScale(*world.planet, position) * grace;
        thrust = landingLift;
        drag = fallDrag = landingDrag;
        limit = landingMaxSpeed * std::max(1.0, pullBoost(pullInward(*world.planet, position), pullDepth(*world.planet)));
    } else {
        const double settled = arrivalTicks <= 0 ? 1 : smooth(1 - double(arrivalTicks) / arrivalTicksFull);
        const double ground = 0.08 * world.gravity;
        pull = lerp(settled, landingPull, ground);
        thrust = lerp(settled, landingLift, ground + 0.05);
        drag = lerp(settled, landingDrag, 0.96);
        fallDrag = lerp(settled, landingDrag, 0.98);
        limit = landingMaxSpeed;
    }
    const double radial = glm::dot(velocity, normal);
    const Vec along = velocity - normal * radial;
    const double fallen = space ? radial * fallDrag - pull : (radial - pull) * fallDrag;
    Vec next = along * drag + normal * fallen + rotation * Vec(0, 1, 0) * (thrust * throttleLevel);
    if (arrivalTicks > 0) { // settleArrival
        double now = glm::dot(next, normal);
        Vec flat = next - normal * now;
        const double wanted = space ? std::max(now, arrivalRadial) : std::min(now, arrivalRadial);
        now += std::clamp(wanted - now, -0.02, 0.02);
        if (const double speed = glm::length(flat); !space && speed > landingMaxTangent) flat *= std::max(landingMaxTangent, speed * 0.97) / speed;
        next = flat + normal * now;
    }
    const double allowed = std::max(limit, carrySpeed);
    if (space) {
        if (const double speed = glm::length(next); speed > allowed) next *= std::max(allowed, speed * 0.95) / speed;
    } else { // limitGround: falling is free.
        const double now = glm::dot(next, normal), rise = std::max(now, 0.0);
        const Vec flat = next - normal * now;
        const double speed = std::sqrt(glm::dot(flat, flat) + rise * rise);
        if (speed > allowed) {
            const double factor = std::max(allowed, speed * 0.985) / speed;
            next = flat * factor + normal * (now > 0 ? now * factor : now);
        }
    }
    carrySpeed = carrySpeed * 0.97 > limit ? carrySpeed * 0.97 : 0;
    if (arrivalTicks > 0) --arrivalTicks;
    velocity = next;
}

void Ship::requestLanding(World const& world) {
    if (!world.space || !world.planet || landingCooldown > 0 || landingLocked) return;
    const auto& planet = *world.planet;
    const double distance = planet.reach(position);
    // Inside the planet itself there is nothing left to wait for.
    if (distance > planet.surface() && landingLevel < landingReady) return;
    if (distance > planet.landing()) return;
    const int wait = std::min(200, int(pullDepth(planet) * 0.5));
    if (landingTicks < wait && distance > planet.surface() + (planet.landing() - planet.surface()) * 0.5) return;
    landingFace = faceOf(planet, position, landingFace);
    landingCooldown = requestCooldown;
    request = Request{planet.id, alignment(planet, position, landingFace)};
}
std::optional<Ship::Request> Ship::takeRequest() { return std::exchange(request, std::nullopt); }

void Ship::arrive(Vec at, Quat align, bool space) {
    position = at;
    velocity = align * velocity;
    rotation = glm::normalize(align * rotation);
    // SpaceshipController.restore, carry and lockLanding.
    landingLevel = 1;
    reverseOpening = reverseLevel >= 0.5;
    reverseWanted = reverseSpent = landingBased = false;
    landingBlend = landingPitch = landingRoll = 0;
    arrivalTicks = landingTicks = landingCooldown = 0;
    turnStage = Turn::None;
    landingEngaged = true;
    landingFace.reset();
    facePlanet = -1;
    landingLocked = space;
    carrySpeed = glm::length(velocity);
    request.reset();
    current.position = position, current.velocity = velocity, current.rotation = rotation, current.spin = Vec(0);
    current.landing = 1;
}

void Ship::advanceReverse(bool space, Axes const& axes) {
    const bool wantsBrake = space && axes.brake > 0 && landingLevel <= 0;
    if (!wantsBrake) reverseSpent = false;
    reverseWanted = wantsBrake && !reverseSpent;
    if (reverseLevel <= 0) reverseOpening = reverseWanted && glm::dot(velocity, velocity) > 4e-4;
    else if (reverseLevel >= 1) reverseOpening = reverseWanted;
    reverseLevel = clamp01(reverseLevel + (reverseOpening ? reverseStep : -reverseStep));
}

void Ship::advanceBoost(bool space, Axes const& axes) {
    const bool wanted = space && axes.boost > 0 && axes.throttle > 0 && reverseLevel <= 0 && landingLevel <= 0;
    boostLevel = clamp01(boostLevel + (wanted ? superRise : -superFall));
}

void Ship::turnHull(World const& world) {
    if (pitchRate == 0 && yawRate == 0 && rollRate == 0) return;
    const Quat next = glm::normalize(rotation * turnZ(rollRate * degree) * turnY(yawRate * degree) * turnX(pitchRate * degree));
    if (blocked(position, next, landingLevel, world.obstacles) && !blocked(position, rotation, landingLevel, world.obstacles)) {
        pitchRate = yawRate = rollRate = 0;
        return;
    }
    rotation = next;
}

// Only ever in space: over a planet's surface the ship hovers (flyLanding).
void Ship::propel() {
    const Vec forward = rotation * Vec(0, 0, -1);
    const double speed = glm::length(velocity);
    Vec steered = velocity;
    if (throttleLevel > 0 && reverseLevel <= 0 && speed > 0.02) steered = glm::mix(velocity, forward * speed, grip * throttleLevel);
    Vec next = steered * spaceDrag + forward * (throttleLevel * (1 - reverseLevel) * thrustAcceleration * (1 + superThrust * boostLevel));
    if (reverseLevel >= 1 && reverseWanted) { // reverseBurn
        const double now = glm::length(next), burn = std::clamp(now * 0.1, 0.05, 0.3);
        if (now <= burn) reverseSpent = true, next = Vec(0);
        else next *= (now - burn) / now;
    }
    const double limit = maxSpaceSpeed * (1 + superSpeed * boostLevel);
    if (const double now = glm::length(next); now > limit) next *= boostLevel > 0 ? limit / now : std::max(limit / now, 0.985);
    velocity = next;
}

// ---- Effects and animation -----------------------------------------------------------------------
namespace {
constexpr int boomTicks = 40, manualTicks = 50, cabinCloseTicks = 60, cabinSeatTicks = 14;
double toward(double current, double target, double step) {
    return current < target ? std::min(current + step, target) : std::max(current - step, target);
}
}

void Ship::resetPose(bool piloted) {
    current = {};
    current.position = position, current.rotation = rotation;
    current.landing = landingLevel, current.reversal = reverseLevel;
    current.seated = piloted;
    emptyTicks = cabinCloseTicks;
    seatedTicks = piloted ? cabinSeatTicks : 0;
    held = 0;
    burstAge = 1000;
    posed = true;
}

void Ship::advancePose(Axes const& axes, bool piloted, Vec before, Quat rotationBefore) {
    if (!posed) resetPose(piloted);
    auto& p = current;
    p.position = position, p.velocity = position - before, p.rotation = rotation;
    Quat turned = glm::conjugate(rotationBefore) * rotation;
    if (turned.w < 0) turned = -turned;
    p.spin = rotation * (Vec(turned.x, turned.y, turned.z) * 2.0);
    p.landing = landingLevel, p.reversal = reverseLevel;
    p.turn = turnStage;
    p.turnProgress = turnStage == Turn::Spin ? clamp01(turnTicks / turnSpinTicks) : turnStage == Turn::Burst ? 1 : 0;

    // ShipEffects.VibesState
    const double previousBoost = p.boost;
    p.boost = boostLevel;
    p.brake += (brakeStrength(glm::length(p.velocity)) - p.brake) * 0.35;
    p.throttle += (throttleLevel - p.throttle) * (throttleLevel > p.throttle ? 0.35 : 0.12);
    p.reverse = clamp01(p.reverse + (reverseLevel >= 0.9 && p.brake > 0.02 ? 0.12 : -0.1));
    held = p.boost > 0 && p.boost >= previousBoost ? held + 1 : 0;
    burstAge = std::min(burstAge + 1, 1000.0);
    if (held == boomTicks) burstAge = 0, manualBurst = false;
    if (std::exchange(burstPending, false)) burstAge = 0, manualBurst = true;
    p.charge = held < boomTicks ? double(held) / boomTicks : 0;
    p.burstAge = burstAge;
    const bool boomed = held >= boomTicks;
    p.boomed = boomed || (manualBurst && burstAge < manualTicks);
    const double age = boomed ? held - boomTicks : 0;
    double width = 1, length = 1, glow = 1 + 1.2 * (manualBurst ? 1 - fade(0, 10, burstAge) : 0);
    if (p.boost > 0) {
        const double released = boomed ? fade(0, 5, age) : 0, swell = boomed ? 1 - fade(0, 24, age) : p.charge * p.charge;
        const double shortened = 1 - 0.35 * (boomed ? 1 : p.charge), flash = boomed ? 1 - fade(0, 10, age) : 0;
        width = lerp(p.boost * released, 1, 0.55) * (1 + 0.7 * swell);
        length = lerp(released, shortened, 1 + p.boost);
        glow = 1 + 0.6 * p.boost + 0.5 * p.charge + 1.2 * flash;
    }
    p.width += (width - p.width) * 0.3, p.length += (length - p.length) * 0.3, p.glow += (glow - p.glow) * 0.3;

    // ShipAnimation.WobbleState
    emptyTicks = piloted ? 0 : std::min(emptyTicks + 1, cabinCloseTicks);
    seatedTicks = piloted ? seatedTicks + 1 : 0;
    const double cabin = piloted ? seatedTicks < cabinSeatTicks : emptyTicks < cabinCloseTicks;
    p.cabin = toward(p.cabin, cabin, cabin > p.cabin ? 0.08 : 0.06);
    p.landedCabin = landingLevel >= 0.999;
    const auto follow = [](double& value, double target) { value += (target - value) * 0.2; };
    follow(p.pitch, piloted ? axes.pitch : 0), follow(p.yaw, piloted ? axes.yaw : 0), follow(p.roll, piloted ? axes.roll : 0);
    follow(p.stickThrottle, throttleLevel), follow(p.stickBoost, boostLevel);
    p.seated = toward(p.seated, piloted, 0.07);
}

Pose mix(Pose const& a, Pose const& b, double t) {
    Pose out = b;
    for (auto member : {&Pose::position, &Pose::velocity, &Pose::spin}) out.*member = glm::mix(a.*member, b.*member, t);
    for (auto member : {&Pose::landing, &Pose::reversal, &Pose::turnProgress, &Pose::boost, &Pose::brake, &Pose::throttle, &Pose::charge, &Pose::reverse,
                        &Pose::width, &Pose::length, &Pose::glow, &Pose::cabin, &Pose::pitch, &Pose::yaw, &Pose::roll, &Pose::seated,
                        &Pose::stickThrottle, &Pose::stickBoost})
        out.*member = lerp(t, a.*member, b.*member);
    if (a.turn != b.turn) out.turnProgress = b.turnProgress;
    out.rotation = glm::normalize(glm::slerp(a.rotation, b.rotation, t));
    out.burstAge = std::max(0.0, b.burstAge - 1 + t);
    out.landedCabin = a.landedCabin && b.landedCabin;
    return out;
}
}
