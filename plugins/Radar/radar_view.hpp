#pragma once

#include <cmath>

namespace radar {
struct Point {
    float x{}, y{};
    bool edge{};
};

// Azur's horizontal plane is X/Z; positive Z is up on this world-axis display.
inline Point Project(double x, double z, double range, float radius) noexcept {
    const double distance = std::hypot(x, z);
    const bool edge = distance > range;
    const double scale = radius / (edge ? distance : range);
    return {static_cast<float>(x * scale), static_cast<float>(-z * scale), edge};
}
}  // namespace radar
