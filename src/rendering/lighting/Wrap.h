#pragma once
#include <algorithm>

namespace cosmos {
// Every sunlit layer (surfaces, atmosphere sun mask) uses the same wrap, so the terminator
// lands in the same place on all of them. Light reaches about 8 degrees past the 90-degree line.
inline constexpr double terminatorWrap = 0.1455;

inline double wrapDiffuse(double normalDotLight) {
    return std::max((normalDotLight + terminatorWrap) / (1 + terminatorWrap), 0.0);
}
}
