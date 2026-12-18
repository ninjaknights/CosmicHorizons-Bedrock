#include "integration/minecraft/SolarClock.h"

#include <atomic>

namespace cosmos {
namespace {
constexpr std::uint64_t none = ~0ull;
std::atomic<std::uint64_t> latest{none};
}

void publishServerTick(std::uint64_t tick) { latest.store(tick, std::memory_order_relaxed); }
void clearServerTick() { latest.store(none, std::memory_order_relaxed); }

std::optional<std::uint64_t> serverTick() {
    const auto tick = latest.load(std::memory_order_relaxed);
    if (tick == none) return std::nullopt;
    return tick;
}
}
