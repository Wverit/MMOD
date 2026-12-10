#pragma once

// The Unity free camera's looking and flying: where it looks as yaw and pitch (degrees; Unity's
// yaw turns about up, Y, and a positive pitch looks down, as Quaternion.Euler(pitch, yaw, 0)),
// to and from Unity's rotations (quaternions, x y z w), and a step of flying with keys held.

#include <algorithm>
#include <array>
#include <cmath>

namespace mmod::free_look {

struct Look {
    double yaw = 0;
    double pitch = 0;
};

constexpr double kPi = 3.14159265358979323846;

// Where a rotation looks (its forward, +Z, turned by it); roll is dropped.
inline Look from_unity(const std::array<double, 4>& q) {
    const double x = q[0], y = q[1], z = q[2], w = q[3];
    const double fx = 2 * (x * z + w * y), fy = 2 * (y * z - w * x), fz = 1 - 2 * (x * x + y * y);
    Look look;
    look.yaw = std::atan2(fx, fz) * 180 / kPi;
    look.pitch = -std::asin(std::clamp(fy, -1.0, 1.0)) * 180 / kPi;
    return look;
}

// Quaternion.Euler(pitch, yaw, 0): pitched about X first, then turned about Y.
inline std::array<double, 4> to_unity(const Look& look) {
    const double hy = look.yaw * kPi / 360, hp = look.pitch * kPi / 360;
    const double cy = std::cos(hy), sy = std::sin(hy), cp = std::cos(hp), sp = std::sin(hp);
    return {cy * sp, sy * cp, -sy * sp, cy * cp};
}

// The mouse moved by (dx, dy) counts: turned by `degrees_per_count`, never past straight up or down.
inline Look turned(Look look, double dx, double dy, double degrees_per_count = 0.1) {
    look.yaw = std::remainder(look.yaw + dx * degrees_per_count, 360.0);
    look.pitch = std::clamp(look.pitch + dy * degrees_per_count, -89.0, 89.0);
    return look;
}

// `seconds` of flying: ahead (+1 forward, -1 back), side (+1 right), up (+1 up, along the world's
// up) at `speed` units a second, forward being where it looks.
inline std::array<double, 3> flown(std::array<double, 3> at, const Look& look, double ahead, double side, double up, double speed,
                                   double seconds) {
    const double y = look.yaw * kPi / 180, p = look.pitch * kPi / 180;
    const double fx = std::sin(y) * std::cos(p), fy = -std::sin(p), fz = std::cos(y) * std::cos(p);
    const double rx = std::cos(y), rz = -std::sin(y);
    const double d = speed * seconds;
    at[0] += (fx * ahead + rx * side) * d;
    at[1] += (fy * ahead + up) * d;
    at[2] += (fz * ahead + rz * side) * d;
    return at;
}

}  // namespace mmod::free_look
