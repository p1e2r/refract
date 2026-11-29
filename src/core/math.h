#pragma once
#include <cmath>
#include <cstdint>
#include <array>
#include <algorithm>

namespace rf {

constexpr float kPi = 3.14159265358979f;
inline float deg2rad(float d) { return d * kPi / 180.f; }
inline float rad2deg(float r) { return r * 180.f / kPi; }

struct Vec2 { float x = 0, y = 0; };
struct Vec3 {
    float x = 0, y = 0, z = 0;
    Vec3() = default;
    constexpr Vec3(float a, float b, float c) : x(a), y(b), z(c) {}
    float& operator[](int i) { return (&x)[i]; }
    float operator[](int i) const { return (&x)[i]; }
    Vec3 operator+(Vec3 o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(Vec3 o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    Vec3 operator/(float s) const { return {x / s, y / s, z / s}; }
    Vec3 operator-() const { return {-x, -y, -z}; }
    Vec3& operator+=(Vec3 o) { x += o.x; y += o.y; z += o.z; return *this; }
    Vec3& operator-=(Vec3 o) { x -= o.x; y -= o.y; z -= o.z; return *this; }
    Vec3& operator*=(float s) { x *= s; y *= s; z *= s; return *this; }
};
inline float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float length(Vec3 a) { return std::sqrt(dot(a, a)); }
inline Vec3 normalize(Vec3 a) { float l = length(a); return l > 1e-8f ? a / l : Vec3{0, 0, 0}; }
inline Vec3 vmin(Vec3 a, Vec3 b) { return {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)}; }
inline Vec3 vmax(Vec3 a, Vec3 b) { return {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)}; }
inline Vec3 lerp(Vec3 a, Vec3 b, float t) { return a + (b - a) * t; }

struct Vec4 { float x = 0, y = 0, z = 0, w = 0; };

// Column-major 4x4 (OpenGL convention). m[col*4+row]
struct Mat4 {
    float m[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    float& at(int r, int c) { return m[c * 4 + r]; }
    float at(int r, int c) const { return m[c * 4 + r]; }
    static Mat4 identity() { return {}; }
    Mat4 operator*(const Mat4& b) const {
        Mat4 r;
        for (int c = 0; c < 4; c++)
            for (int rr = 0; rr < 4; rr++) {
                float s = 0;
                for (int k = 0; k < 4; k++) s += at(rr, k) * b.at(k, c);
                r.at(rr, c) = s;
            }
        return r;
    }
    Vec4 operator*(Vec4 v) const {
        return {at(0,0)*v.x + at(0,1)*v.y + at(0,2)*v.z + at(0,3)*v.w,
                at(1,0)*v.x + at(1,1)*v.y + at(1,2)*v.z + at(1,3)*v.w,
                at(2,0)*v.x + at(2,1)*v.y + at(2,2)*v.z + at(2,3)*v.w,
                at(3,0)*v.x + at(3,1)*v.y + at(3,2)*v.z + at(3,3)*v.w};
    }
    static Mat4 perspective(float fovyRad, float aspect, float zn, float zf) {
        Mat4 r; float f = 1.f / std::tan(fovyRad * 0.5f);
        r.m[0] = f / aspect; r.m[5] = f; r.m[10] = (zf + zn) / (zn - zf); r.m[11] = -1;
        r.m[14] = 2 * zf * zn / (zn - zf); r.m[15] = 0;
        return r;
    }
    // View matrix from eye + orthonormal basis (forward, left, up) in Source Z-up world.
    // Camera looks down -Z in GL eye space: eyeX = -left(=right), eyeY = up, eyeZ = -forward
    static Mat4 view(Vec3 eye, Vec3 fwd, Vec3 left, Vec3 up) {
        Mat4 r; Vec3 right = -left;
        r.at(0,0) = right.x; r.at(0,1) = right.y; r.at(0,2) = right.z; r.at(0,3) = -dot(right, eye);
        r.at(1,0) = up.x;    r.at(1,1) = up.y;    r.at(1,2) = up.z;    r.at(1,3) = -dot(up, eye);
        r.at(2,0) = -fwd.x;  r.at(2,1) = -fwd.y;  r.at(2,2) = -fwd.z;  r.at(2,3) = dot(fwd, eye);
        r.at(3,0) = 0; r.at(3,1) = 0; r.at(3,2) = 0; r.at(3,3) = 1;
        return r;
    }
};

// Source angles: pitch (down positive), yaw, roll — degrees.
inline void angleVectors(float pitch, float yaw, Vec3& fwd, Vec3& left, Vec3& up) {
    float p = deg2rad(pitch), y = deg2rad(yaw);
    fwd = {std::cos(p) * std::cos(y), std::cos(p) * std::sin(y), -std::sin(p)};
    left = {-std::sin(y), std::cos(y), 0};
    up = cross(fwd, left);
}

} // namespace rf
