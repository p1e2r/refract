#pragma once
// Rigid transforms in Source's Z-up world (clean-room). Rotation stored as three world-space axis columns:
// ax[0] = local +X (forward), ax[1] = local +Y (left), ax[2] = local +Z (up).
#include "core/math.h"

namespace rf {

struct Xf {
    Vec3 o{0, 0, 0};
    Vec3 ax[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};

    Vec3 apply(Vec3 p) const { return o + ax[0] * p.x + ax[1] * p.y + ax[2] * p.z; }
    Vec3 rotate(Vec3 d) const { return ax[0] * d.x + ax[1] * d.y + ax[2] * d.z; }
    Vec3 invRotate(Vec3 d) const { return {dot(d, ax[0]), dot(d, ax[1]), dot(d, ax[2])}; }
    Vec3 invApply(Vec3 p) const { return invRotate(p - o); }
    Xf operator*(const Xf& b) const {            // this ∘ b  (apply b first)
        Xf r; r.o = apply(b.o);
        for (int i = 0; i < 3; i++) r.ax[i] = rotate(b.ax[i]);
        return r;
    }
    Xf inverse() const {
        Xf r;
        for (int i = 0; i < 3; i++) r.ax[i] = {ax[0][i], ax[1][i], ax[2][i]};
        r.o = -r.rotate(o);
        return r;
    }
    bool isIdentity() const {
        return length(o) < 1e-4f && ax[0].x > 0.99999f && ax[1].y > 0.99999f && ax[2].z > 0.99999f;
    }
    // Column-major 4x4 (same convention as Mat4 / sourceTransform()): model -> world.
    Mat4 toMat4() const {
        Mat4 m;
        for (int c = 0; c < 3; c++) { m.at(0, c) = ax[c].x; m.at(1, c) = ax[c].y; m.at(2, c) = ax[c].z; m.at(3, c) = 0; }
        m.at(0, 3) = o.x; m.at(1, 3) = o.y; m.at(2, 3) = o.z; m.at(3, 3) = 1;
        return m;
    }
    // Source angles (pitch yaw roll, degrees).
    static Xf fromAngles(Vec3 origin, Vec3 ang) {
        float sp = std::sin(deg2rad(ang.x)), cp = std::cos(deg2rad(ang.x));
        float sy = std::sin(deg2rad(ang.y)), cy = std::cos(deg2rad(ang.y));
        float sr = std::sin(deg2rad(ang.z)), cr = std::cos(deg2rad(ang.z));
        Xf r; r.o = origin;
        r.ax[0] = {cp * cy, cp * sy, -sp};
        Vec3 right{-sr * sp * cy + cr * sy, -sr * sp * sy - cr * cy, -sr * cp};
        r.ax[1] = -right;
        r.ax[2] = {cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp};
        return r;
    }
    // Rotation of `deg` degrees about a unit axis (right-handed), no translation.
    static Xf axisAngle(Vec3 axis, float deg) {
        float a = deg2rad(deg), c = std::cos(a), s = std::sin(a), t = 1 - c;
        Vec3 n = normalize(axis);
        Xf r;
        r.ax[0] = {t * n.x * n.x + c, t * n.x * n.y + s * n.z, t * n.x * n.z - s * n.y};
        r.ax[1] = {t * n.x * n.y - s * n.z, t * n.y * n.y + c, t * n.y * n.z + s * n.x};
        r.ax[2] = {t * n.x * n.z + s * n.y, t * n.y * n.z - s * n.x, t * n.z * n.z + c};
        return r;
    }
    Vec3 toAngles() const {   // inverse of fromAngles (degrees)
        Vec3 f = ax[0], l = ax[1], u = ax[2];
        float xy = std::sqrt(f.x * f.x + f.y * f.y);
        Vec3 a;
        if (xy > 0.001f) {
            a.y = rad2deg(std::atan2(f.y, f.x));
            a.x = rad2deg(std::atan2(-f.z, xy));
            a.z = rad2deg(std::atan2(l.z, u.z));
        } else {
            a.y = rad2deg(std::atan2(-l.x, l.y));
            a.x = rad2deg(std::atan2(-f.z, xy));
            a.z = 0;
        }
        return a;
    }
};

} // namespace rf
