#pragma once
#include <cstdint>

namespace cosmos {
bool installWorldPass();
bool removeWorldPass();
std::uint64_t resetSpaceSession();
void toggleSpace(std::uint64_t session);
void leaveWorld(std::uint64_t session);
}
