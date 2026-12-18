#include "integration/renderdragon/ShipView.h"
#include "integration/minecraft/FlightLog.h"
#include "flight/GameCamera.h"

#include "ll/api/memory/Hook.h"
#include "ll/api/mod/NativeMod.h"
#include "mc/client/game/IClientInstance.h"
#include "mc/client/gui/screens/ScreenContext.h"
#include "mc/client/options/IOptionRegistry.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/client/renderer/BaseActorRenderContext.h"
#include "mc/client/renderer/actor/ActorRenderDispatcher.h"
#include "mc/client/renderer/game/LevelRendererCamera.h"
#include "mc/client/renderer/game/LevelRendererPlayer.h"
#include "mc/deps/core/math/Vec2.h"
#include "mc/deps/core/math/Vec3.h"
#include "mc/deps/ecs/gamerefs_entity/EntityContext.h"
#include "mc/deps/renderer/Camera.h"
#include "mc/entity/components/ActorHeadRotationComponent.h"
#include "mc/entity/components/ActorRotationComponent.h"
#include "mc/entity/components/MobBodyRotationComponent.h"
#include "mc/legacy/ActorUniqueID.h"
#include "mc/world/actor/Actor.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/phys/AABB.h"

#include <glm/geometric.hpp>
#include <glm/matrix.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <mutex>
#include <numbers>
#include <optional>
#include <utility>
#include <vector>

namespace cosmos {
namespace {
using flight::Quat;
using flight::Vec;
using Clock = std::chrono::steady_clock;
constexpr double degree = std::numbers::pi / 180;

auto& logger() { return ll::mod::NativeMod::current()->getLogger(); }
Vec vec(Vec3 const& v) { return {v.x, v.y, v.z}; }

std::mutex viewMutex;
struct View {
    Clock::time_point last{};
    std::int64_t ship = 0;
    flight::ChaseCamera chase;
    Clock::time_point flown{}; // The last frame aboard.
    bool clockTicked = false;  // Since the last world pass.
    // The pilot's own view, read as the mouse.
    struct {
        bool known = false, set = false;
        double yaw = 0, pitch = 0, setYaw = 0, setPitch = 0;
        // Straight from the game's own turning of the player (MouseTurn), once that is seen to work.
        bool direct = false;
        double turnedYaw = 0, turnedPitch = 0, heading = 0;
    } look;
    // The game's camera axes: which way its view matrix counts up, and whether we can replace it.
    double up = 1;
    bool active = false, failed = false, logged = false, confirmed = false;
    int misses = 0;
    glm::mat4 set{1}, vanilla{1};
    Vec origin{};
    // The rider.
    bool riderLogged = false;
    int depth = 0;
} view;

double wrap(double degrees) { return std::remainder(degrees, 360.0); }

// The flight record's picture rows, about 20 a second.
struct {
    Clock::time_point since{};
    int frames = 0;
    double longest = 0, yaw = 0, pitch = 0;
} record;

// How far the mouse moved the pilot's view since the last frame. The view itself is not used while
// flying, so it is put back to the ship's heading whenever it strays, to stay clear of its limits.
void readMouse(LocalPlayer& player, flight::Pose const& pose, double seconds) {
    auto& look = view.look;
    const double pitch = player.getRotation().x, yaw = player.getRotation().y;
    const Vec ahead = pose.rotation * Vec(0, 0, -1);
    look.heading = std::abs(ahead.y) < 0.99 ? std::atan2(-ahead.x, ahead.z) / degree : yaw;
    if (look.direct) {
        const double dYaw = std::exchange(look.turnedYaw, 0), dPitch = std::exchange(look.turnedPitch, 0);
        record.yaw += dYaw, record.pitch += dPitch;
        steerShip(dYaw, dPitch, seconds);
        return;
    }
    if (!look.known) {
        look.known = true, look.set = false, look.yaw = yaw, look.pitch = pitch;
        return;
    }
    double dYaw = wrap(yaw - look.yaw), dPitch = pitch - look.pitch;
    if (look.set) { // The jump we asked for is large: whichever is nearer tells whether it happened.
        const double sYaw = wrap(yaw - look.setYaw), sPitch = pitch - look.setPitch;
        if (std::abs(sYaw) + std::abs(sPitch) < std::abs(dYaw) + std::abs(dPitch)) dYaw = sYaw, dPitch = sPitch;
    }
    look.yaw = yaw, look.pitch = pitch, look.set = false;
    if (std::abs(dYaw) >= 60 || std::abs(dPitch) >= 60) dYaw = dPitch = 0;
    record.yaw += dYaw, record.pitch += dPitch;
    steerShip(dYaw, dPitch, seconds);
    const double heading = look.heading;
    if (std::abs(pitch) > 50 || std::abs(wrap(heading - yaw)) > 75) {
        look.set = true, look.setYaw = heading, look.setPitch = 0;
        player.setRotationWrapped(Vec2(0, float(heading)));
        player.setYHeadRot(float(heading));
    }
}

// The game turns its player by the mouse here, once a frame. Measured on the spot, the turn can't
// be mistaken for anything else that turns the player, nor stop at the top and bottom of the view.
LL_TYPE_INSTANCE_HOOK(MouseTurn, ll::memory::HookPriority::Normal, LocalPlayer, &LocalPlayer::localPlayerTurn, void, Vec2 const& deltaRot) {
    auto* vehicle = getVehicle();
    if (!vehicle || !isShip(*vehicle)) return origin(deltaRot);
    {
        std::scoped_lock lock(viewMutex);
        const auto& look = view.look;
        if (look.direct && (std::abs(getRotation().x) > 40 || std::abs(wrap(look.heading - getRotation().y)) > 60)) {
            setRotationWrapped(Vec2(0, float(look.heading)));
            setYHeadRot(float(look.heading));
        }
    }
    const double pitch = getRotation().x, yaw = getRotation().y;
    origin(deltaRot);
    const double dYaw = wrap(getRotation().y - yaw), dPitch = getRotation().x - pitch;
    if (dYaw == 0 && dPitch == 0) return;
    std::scoped_lock lock(viewMutex);
    view.look.direct = true;
    view.look.turnedYaw += dYaw, view.look.turnedPitch += dPitch;
}

// CameraMixin: nothing may stand between the pilot and the camera.
Vec clipped(LocalPlayer& player, Vec from, Vec to) {
    constexpr double margin = 0.2;
    const Vec low = glm::min(from, to) - margin, high = glm::max(from, to) + margin, step = to - from;
    std::vector<::AABB> boxes;
    static_cast<BlockSource const&>(player.getDimensionBlockSource())
        .fetchAABBs(boxes, ::AABB(Vec3(float(low.x), float(low.y), float(low.z)), Vec3(float(high.x), float(high.y), float(high.z))), false);
    double reach = 1;
    for (const auto& box : boxes) {
        const Vec a = vec(box.min) - margin, b = vec(box.max) + margin;
        double enter = 0, exit = 1;
        for (int i = 0; i < 3 && enter <= exit; ++i) {
            if (std::abs(step[i]) < 1e-9) {
                if (from[i] < a[i] || from[i] > b[i]) exit = -1;
                continue;
            }
            const double t0 = (a[i] - from[i]) / step[i], t1 = (b[i] - from[i]) / step[i];
            enter = std::max(enter, std::min(t0, t1)), exit = std::min(exit, std::max(t0, t1));
        }
        if (enter <= exit && enter > 0) reach = std::min(reach, enter);
    }
    return from + step * reach;
}

// ---- The game's camera ------------------------------------------------------------------------------
using flight::FrustumData, flight::moved, flight::planesMatch;
static_assert(sizeof(Frustum) == sizeof(FrustumData));
FrustumData read(void const* at) {
    FrustumData out;
    std::memcpy(out.data(), at, sizeof(out));
    return out;
}

glm::mat4& top(::MatrixStack& stack) { return *stack.getTop()._m; }

// Gives a camera a new view and projection, with everything the game derives from them.
void replace(mce::Camera& camera, glm::dmat4 const& viewNow, glm::dmat4 const& projectionNow) {
    const glm::dmat4 before = glm::dmat4(top(*camera.projectionMatrixStack)) * glm::dmat4(top(*camera.viewMatrixStack));
    const auto old = read(&*camera.mFrustum);
    top(*camera.viewMatrixStack) = glm::mat4(viewNow);
    top(*camera.projectionMatrixStack) = glm::mat4(projectionNow);
    camera.updateViewMatrixDependencies();
    if (read(&*camera.mFrustum) == old && planesMatch(old, before)) {
        const auto now = moved(old, before, projectionNow * viewNow);
        std::memcpy(static_cast<void*>(&*camera.mFrustum), now.data(), sizeof(now));
    }
}

// What the game's cameras looked like, in four letters, for the flight record.
std::string useShipCamera(LevelRendererPlayer& renderer, mce::Camera& camera, flight::ChaseCamera::Shot const& shot) {
    const glm::dmat4 before(top(*camera.viewMatrixStack)), projection(top(*camera.projectionMatrixStack));
    // The world is drawn around the camera's target (the player's eyes); the view matrix then steps
    // back to the camera.
    auto& cameraPos = *renderer.mCameraPos;
    const Vec target = vec(*renderer.mCameraTargetPos), step = flight::cameraStep(before);
    const Vec fromCamera = vec(cameraPos) - step;
    const Vec origin = glm::distance(target, vec(cameraPos)) < 64 ? target : fromCamera;

    const auto made = flight::gameView(before, projection, shot, origin, view.up);
    if (!made) return "not plain,,,";
    const auto &now = made->view, &wider = made->projection;

    // The same camera again in world coordinates, and the culler's copy of either frustum.
    auto& world = *renderer.mWorldSpaceCamera;
    const glm::dmat4 worldView(top(*world.viewMatrixStack)), shift = glm::inverse(before) * worldView;
    const auto cameraFrustum = read(&*camera.mFrustum), worldFrustum = read(&*world.mFrustum), culler = read(&*renderer.mFrustumCuller);
    bool sameTurn = true;
    for (int c = 0; c < 3; ++c)
        for (int r = 0; r < 3; ++r) sameTurn &= std::abs(shift[c][r] - (c == r)) < 1e-3;
    replace(camera, now, wider);
    if (&world != &camera && sameTurn) replace(world, now * shift, wider);
    if (culler == worldFrustum) std::memcpy(static_cast<void*>(&*renderer.mFrustumCuller), &*world.mFrustum, sizeof(FrustumData));
    else if (culler == cameraFrustum) std::memcpy(static_cast<void*>(&*renderer.mFrustumCuller), &*camera.mFrustum, sizeof(FrustumData));
    cameraPos = Vec3(float(shot.position.x), float(shot.position.y), float(shot.position.z));

    view.active = true, view.origin = origin, view.set = glm::mat4(now), view.vanilla = glm::mat4(before);
    if (!view.logged) {
        view.logged = true;
        logger().info("Ship camera: axes {:.0f} {:.0f} {:.0f}, target {:.2f} {:.2f} {:.2f}, camera less its step {:.2f} {:.2f} {:.2f}, ship {:.2f} {:.2f} {:.2f}, "
                      "frustum planes {}, world camera {}, culler copy {}",
                      made->axes.x, made->axes.y, made->axes.z, target.x, target.y, target.z, fromCamera.x, fromCamera.y, fromCamera.z, shot.pivot.x, shot.pivot.y, shot.pivot.z,
                      planesMatch(cameraFrustum, projection * before) ? "known" : "unknown", sameTurn ? "set" : "left",
                      culler == worldFrustum ? "world" : culler == cameraFrustum ? "camera" : "none");
    }
    return std::format("ours,{},{},{}", planesMatch(cameraFrustum, projection * before) ? "known" : "unknown", sameTurn ? "set" : "left",
                       culler == worldFrustum ? "world" : culler == cameraFrustum ? "camera" : "none");
}

void recordFrame(LocalPlayer& player, Actor& ship, ShipSight const& seen, Vec target, double seconds, int perspective, std::string const& cameras) {
    const auto now = Clock::now();
    ++record.frames, record.longest = std::max(record.longest, seconds);
    if (now - record.since < std::chrono::milliseconds(50)) return;
    const auto& p = seen.pose;
    const Vec ahead = p.rotation * Vec(0, 0, -1), entity = vec(ship.getPosition()) - p.position, eyes = target - p.position;
    logFlight(std::format("C,{},{:.1f},{},{:.2f},{:.3f},{:.3f},{:.3f},{:.4f},{:.4f},{:.4f},{:.2f},{:.2f},{:.2f},{:.2f},{:.2f},{:.2f},{:.2f},{:.2f},{:.3f},{:.3f},{},{},{}", record.frames,
                          record.longest * 1000, seen.id, shipClockBehind(), p.position.x, p.position.y, p.position.z, ahead.x, ahead.y, ahead.z, eyes.x, eyes.y, eyes.z, entity.x,
                          entity.y, entity.z, player.getRotation().y, player.getRotation().x, record.yaw, record.pitch, int(view.look.direct), perspective, cameras));
    record = {now};
}

LL_TYPE_INSTANCE_HOOK(CameraPass, ll::memory::HookPriority::Normal, LevelRendererPlayer, &LevelRendererPlayer::setupCamera, void, mce::Camera& camera,
                      float alpha) {
    origin(camera, alpha);
    std::scoped_lock lock(viewMutex);
    const auto now = Clock::now();
    const double seconds = view.last == Clock::time_point{} ? 0 : std::min(std::chrono::duration<double>(now - view.last).count(), 0.25);
    view.last = now;
    view.active = false;
    view.clockTicked = true;
    advanceShipClock(seconds);
    auto* player = mClientInstance.getLocalPlayer();
    auto* vehicle = player ? player->getVehicle() : nullptr;
    noteRidden(vehicle && isShip(*vehicle) ? vehicle->getOrCreateUniqueID().rawID : 0);
    const auto seen = vehicle && isShip(*vehicle) ? shipSight(vehicle->getOrCreateUniqueID().rawID) : std::nullopt;
    if (!seen) {
        view.look.known = false, view.look.turnedYaw = view.look.turnedPitch = 0;
        // Between dimensions the pilot is briefly without a ship; the camera then goes on from where it was.
        if (view.chase.active() && now - view.flown > std::chrono::seconds(30)) view.chase.reset();
        if (view.chase.active() && vehicle) view.chase.reset();
        return;
    }
    if (mClientInstance.isShowingMenu()) releaseShipKeys();
    if (view.ship != seen->id) {
        if (seen->arrival && view.chase.active() && now - view.flown < std::chrono::seconds(30)) view.chase.turn(*seen->arrival);
        else view.chase.reset();
        view.ship = seen->id;
        view.look.known = false;
    } else if (now - view.flown > std::chrono::seconds(1)) {
        view.chase.reset();
    }
    view.flown = now;
    readMouse(*player, seen->pose, seconds);
    const int perspective = mClientInstance.getOptions().getPlayerViewPerspective();
    const Vec target = vec(*mCameraTargetPos);
    if (view.failed) return recordFrame(*player, *vehicle, *seen, target, seconds, perspective, "failed,,,");
    const auto kind = perspective == 0 ? flight::View::Cockpit : perspective == 2 ? flight::View::Front : flight::View::Behind;
    const auto head = pilotHead();
    auto shot = view.chase.update(seen->pose, kind, seconds * 20, head.yaw, head.pitch);
    if (kind != flight::View::Cockpit) shot.position = clipped(*player, seen->pose.position + seen->pose.rotation * Vec(0, 1.65, 0.2), shot.position);
    const auto cameras = useShipCamera(*this, camera, shot);
    recordFrame(*player, *vehicle, *seen, target, seconds, perspective, cameras);
}

// ---- The rider --------------------------------------------------------------------------------------
// SpaceshipRider: feet on the seat and facing the nose, turned with the ship. The game draws its
// rider upright where the entity carries them, so the whole drawing is moved.
struct Facing {
    MobBodyRotationComponent* body;
    ActorHeadRotationComponent* head;
    ActorRotationComponent* look;
    MobBodyRotationComponent bodyWas{};
    ActorHeadRotationComponent headWas{};
    ActorRotationComponent lookWas{};

    Facing(Actor& actor, float yaw, float headYaw, float pitch) {
        auto& entity = actor.getEntityContext();
        body = entity.tryGetComponent<MobBodyRotationComponent>().as_ptr();
        head = entity.tryGetComponent<ActorHeadRotationComponent>().as_ptr();
        look = entity.tryGetComponent<ActorRotationComponent>().as_ptr();
        if (body) bodyWas = *body, body->mYBodyRot = body->mYBodyRotO = yaw;
        if (head) headWas = *head, head->mYHeadRot = head->mYHeadRotO = headYaw;
        if (look) lookWas = *look, look->mRot = Vec2(pitch, headYaw), look->mRotPrev = Vec2(pitch, headYaw);
    }
    ~Facing() {
        if (body) *body = bodyWas;
        if (head) *head = headWas;
        if (look) *look = lookWas;
    }
    Facing(Facing const&) = delete;
    Facing& operator=(Facing const&) = delete;
};

// How to move what is drawn of a rider, or nothing for everyone else.
std::optional<glm::mat4> riderPlace(BaseActorRenderContext& context, Actor& rider, Vec target, std::optional<Vec> drawnAt) {
    const auto& screen = context.mScreenContext;
    if (screen.isDrawingUI || screen.subClientId != 0 || context.mIsRenderingOnMap) return std::nullopt;
    auto* vehicle = rider.getVehicle();
    if (!vehicle || !isShip(*vehicle)) return std::nullopt;
    const auto seen = shipSight(vehicle->getOrCreateUniqueID().rawID);
    if (!seen) return std::nullopt;
    // A player's position is at the eyes; the drawing starts at the feet.
    const double lift = rider.getPosition().y - rider.getAABB().min.y;
    const Vec eyes = vec(rider.getInterpolatedPosition(context.mFrameAlpha));
    Vec feet = eyes - Vec(0, lift, 0);
    if (drawnAt) {
        feet = *drawnAt;
        if (std::abs(feet.y - eyes.y) < std::abs(feet.y - eyes.y + lift)) feet.y -= lift;
    }
    const auto& pose = seen->pose;
    const Vec seat = pose.position + pose.rotation * flight::seat;
    if (!view.riderLogged) {
        view.riderLogged = true;
        logger().info("Ship rider: drawn at {:.2f} {:.2f} {:.2f}, position {:.2f} {:.2f} {:.2f}, {:.2f} above the feet, seat {:.2f} {:.2f} {:.2f}", feet.x, feet.y,
                      feet.z, eyes.x, eyes.y, eyes.z, lift, seat.x, seat.y, seat.z);
    }
    if (glm::distance(seat, feet) > 64) return std::nullopt;
    return glm::mat4(flight::riderTransform(pose, target, feet));
}

LL_TYPE_INSTANCE_HOOK(RiderPass, ll::memory::HookPriority::Normal, ActorRenderDispatcher,
                      static_cast<void (ActorRenderDispatcher::*)(BaseActorRenderContext&, Actor&, Vec3 const&, Vec3 const&, Vec2 const&, bool)>(
                          &ActorRenderDispatcher::render),
                      void, BaseActorRenderContext& context, Actor& entity, Vec3 const& target, Vec3 const& pos, Vec2 const& rot, bool ignoreLighting) {
    if (view.depth == 0)
        if (const auto move = riderPlace(context, entity, vec(target), vec(pos))) {
            const auto head = pilotHead();
            const float pitch = float(std::clamp(head.pitch, -90.0, 90.0)), yaw = float(180 + std::clamp(head.yaw, -75.0, 75.0));
            const Facing facing(entity, 180, yaw, pitch);
            auto& world = *context.mScreenContext.camera.worldMatrixStack;
            const auto scope = world.push(false);
            top(world) = top(world) * *move;
            ++view.depth;
            origin(context, entity, target, pos, Vec2(pitch, yaw), ignoreLighting);
            --view.depth;
            return;
        }
    origin(context, entity, target, pos, rot, ignoreLighting);
}
}

std::optional<Vec> shipViewOrigin() {
    std::scoped_lock lock(viewMutex);
    return view.active ? std::optional(view.origin) : std::nullopt;
}

void checkShipView(glm::mat4 const& drawn) {
    std::scoped_lock lock(viewMutex);
    if (!view.active) return;
    double off = 0, vanilla = 0;
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) {
            off = std::max(off, double(std::abs(drawn[c][r] - view.set[c][r])));
            vanilla = std::max(vanilla, double(std::abs(drawn[c][r] - view.vanilla[c][r])));
        }
    if (off < 1e-2) {
        view.misses = 0;
        if (!view.confirmed) logger().info("Ship camera in use");
        view.confirmed = true;
        return;
    }
    view.active = false;
    if (++view.misses == 60) {
        view.failed = true;
        logger().warn("The game draws with another camera ({:.3f} from ours, {:.3f} from its own): ships keep the ordinary view", off, vanilla);
    }
}

void noteShipFrame() {
    std::scoped_lock lock(viewMutex);
    if (std::exchange(view.clockTicked, false)) return;
    const auto now = Clock::now();
    const double seconds = view.last == Clock::time_point{} ? 0 : std::min(std::chrono::duration<double>(now - view.last).count(), 0.25);
    view.last = now;
    advanceShipClock(seconds);
}

bool installShipView() {
    const bool camera = CameraPass::hook() == 0, rider = RiderPass::hook() == 0;
    if (MouseTurn::hook() != 0) logger().warn("Ships steer by the view instead of the mouse: could not hook the player's turning");
    if (!camera) logger().warn("Ship camera unavailable: could not hook the game's camera");
    if (!rider) logger().warn("Ship riders will stay upright: could not hook entity drawing");
    return camera && rider;
}
void removeShipView() {
    CameraPass::unhook();
    MouseTurn::unhook();
    RiderPass::unhook();
    clearShipView();
}
void clearShipView() {
    std::scoped_lock lock(viewMutex);
    const bool failed = view.failed;
    view = {};
    view.failed = failed;
}
}
