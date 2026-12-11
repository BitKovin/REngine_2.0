// rscript_stdlib_math.cpp - embedded <math/geometry> library (rscript source). It does not depend on the math convention.
// The convention-dependent libraries (<math>, <math/convention>, <math/quaternion>, <math/matrix>) are generated in
// rscript_stdlib_convention.cpp.
#include "../rscript.h"

namespace rscript {
namespace {

const char* const kGeometryLibrary = R"RS(#pragma once
// <math/geometry>: rays, planes, boxes, spheres, segments and the usual intersection / distance queries (3D, float).
// Hit distances are returned as Option<float> (the ray parameter t >= 0; None when there is no hit).
#include <math>
#include <math/vector>

struct Ray { vec3 origin; vec3 direction; };           // direction need not be normalised: t is in units of |direction|
struct Plane { vec3 normal; float distance; };         // the points p with Dot(normal, p) == distance
struct AABB { vec3 min; vec3 max; };                   // axis-aligned box
struct Sphere { vec3 center; float radius; };
struct Rect { vec2 min; vec2 max; };                   // axis-aligned 2D rectangle

pure vec3 RayAt(Ray r, float t) { return r.origin + r.direction * t; }

// ---- planes -------------------------------------------------------------------------------------------------
pure Plane PlaneFromPointNormal(vec3 point, vec3 normal) {
    vec3 n = Normalize(normal);
    return Plane(n, Dot(n, point));
}
pure Plane PlaneFromPoints(vec3 a, vec3 b, vec3 c) { return PlaneFromPointNormal(a, Cross(b - a, c - a)); }
pure float SignedDistance(Plane p, vec3 point) { return Dot(p.normal, point) - p.distance; }
pure vec3 ClosestPoint(Plane p, vec3 point) { return point - p.normal * SignedDistance(p, point); }
pure Option<float> RayPlane(Ray r, Plane p) {
    float denom = Dot(p.normal, r.direction);
    if (Abs(denom) < 0.0000001) { return None; }
    float t = (p.distance - Dot(p.normal, r.origin)) / denom;
    if (t < 0.0) { return None; }
    return Some(t);
}

// ---- boxes --------------------------------------------------------------------------------------------------
pure AABB AABBFromCenterExtents(vec3 center, vec3 halfExtents) { return AABB(center - halfExtents, center + halfExtents); }
pure vec3 Center(AABB b) { return (b.min + b.max) * 0.5; }
pure vec3 Size(AABB b) { return b.max - b.min; }
pure vec3 Extents(AABB b) { return (b.max - b.min) * 0.5; }
pure bool Contains(AABB b, vec3 p) {
    return p.x >= b.min.x && p.x <= b.max.x && p.y >= b.min.y && p.y <= b.max.y && p.z >= b.min.z && p.z <= b.max.z;
}
pure bool Overlaps(AABB a, AABB b) {
    return a.min.x <= b.max.x && a.max.x >= b.min.x && a.min.y <= b.max.y && a.max.y >= b.min.y && a.min.z <= b.max.z && a.max.z >= b.min.z;
}
pure AABB Encapsulate(AABB b, vec3 p) { return AABB(Min(b.min, p), Max(b.max, p)); }
pure AABB Union(AABB a, AABB b) { return AABB(Min(a.min, b.min), Max(a.max, b.max)); }
pure AABB Expand(AABB b, float amount) { vec3 e = vec3(amount, amount, amount); return AABB(b.min - e, b.max + e); }
pure vec3 ClosestPoint(AABB b, vec3 p) { return Clamp(p, b.min, b.max); }
pure float DistanceSq(AABB b, vec3 p) { return DistanceSq(p, ClosestPoint(b, p)); }
pure float Distance(AABB b, vec3 p) { return Sqrt(DistanceSq(b, p)); }
// Slab test. A ray starting inside the box hits at t = 0.
pure Option<float> RayAABB(Ray r, AABB b) {
    float tMin = 0.0;
    float tMax = 3.4e38;
    for (int32 axis = 0; axis < 3; axis++) {
        float o = r.origin.x; float d = r.direction.x; float lo = b.min.x; float hi = b.max.x;
        if (axis == 1) { o = r.origin.y; d = r.direction.y; lo = b.min.y; hi = b.max.y; }
        if (axis == 2) { o = r.origin.z; d = r.direction.z; lo = b.min.z; hi = b.max.z; }
        if (Abs(d) < 0.0000000001) {
            if (o < lo || o > hi) { return None; }
        } else {
            float t1 = (lo - o) / d;
            float t2 = (hi - o) / d;
            if (t1 > t2) { float tmp = t1; t1 = t2; t2 = tmp; }
            if (t1 > tMin) { tMin = t1; }
            if (t2 < tMax) { tMax = t2; }
            if (tMin > tMax) { return None; }
        }
    }
    return Some(tMin);
}

// ---- spheres ------------------------------------------------------------------------------------------------
pure bool Contains(Sphere s, vec3 p) { return DistanceSq(s.center, p) <= s.radius * s.radius; }
pure bool Overlaps(Sphere a, Sphere b) { float r = a.radius + b.radius; return DistanceSq(a.center, b.center) <= r * r; }
pure bool Overlaps(Sphere s, AABB b) { return DistanceSq(b, s.center) <= s.radius * s.radius; }
pure Option<float> RaySphere(Ray r, Sphere s) {
    vec3 oc = r.origin - s.center;
    float a = Dot(r.direction, r.direction);
    if (a <= 0.0) { return None; }
    float b = Dot(oc, r.direction);
    float c = Dot(oc, oc) - s.radius * s.radius;
    float disc = b * b - a * c;
    if (disc < 0.0) { return None; }
    float root = Sqrt(disc);
    float t = (-b - root) / a;
    if (t < 0.0) { t = (-b + root) / a; }
    if (t < 0.0) { return None; }
    return Some(t);
}

// ---- segments and triangles -----------------------------------------------------------------------------------
pure vec3 ClosestPointOnSegment(vec3 a, vec3 b, vec3 p) {
    vec3 ab = b - a;
    float l = Dot(ab, ab);
    if (l <= 0.0) { return a; }
    float t = Clamp(Dot(p - a, ab) / l, 0.0, 1.0);
    return a + ab * t;
}
pure float DistanceToSegment(vec3 a, vec3 b, vec3 p) { return Distance(p, ClosestPointOnSegment(a, b, p)); }
// Moeller-Trumbore, front and back faces.
pure Option<float> RayTriangle(Ray r, vec3 a, vec3 b, vec3 c) {
    vec3 e1 = b - a;
    vec3 e2 = c - a;
    vec3 p = Cross(r.direction, e2);
    float det = Dot(e1, p);
    if (Abs(det) < 0.0000000001) { return None; }
    float inv = 1.0 / det;
    vec3 s = r.origin - a;
    float u = Dot(s, p) * inv;
    if (u < 0.0 || u > 1.0) { return None; }
    vec3 q = Cross(s, e1);
    float v = Dot(r.direction, q) * inv;
    if (v < 0.0 || u + v > 1.0) { return None; }
    float t = Dot(e2, q) * inv;
    if (t < 0.0) { return None; }
    return Some(t);
}

// ---- 2D rectangles ---------------------------------------------------------------------------------------------
pure vec2 Center(Rect r) { return (r.min + r.max) * 0.5; }
pure vec2 Size(Rect r) { return r.max - r.min; }
pure bool Contains(Rect r, vec2 p) { return p.x >= r.min.x && p.x <= r.max.x && p.y >= r.min.y && p.y <= r.max.y; }
pure bool Overlaps(Rect a, Rect b) { return a.min.x <= b.max.x && a.max.x >= b.min.x && a.min.y <= b.max.y && a.max.y >= b.min.y; }
pure vec2 ClosestPoint(Rect r, vec2 p) { return Clamp(p, r.min, r.max); }
pure vec2 ClosestPointOnSegment(vec2 a, vec2 b, vec2 p) {
    vec2 ab = b - a;
    float l = Dot(ab, ab);
    if (l <= 0.0) { return a; }
    float t = Clamp(Dot(p - a, ab) / l, 0.0, 1.0);
    return a + ab * t;
}
)RS";

}  // namespace

namespace detail {

void AddMathLibraries(Engine& engine) {
    engine.AddBuiltinLibrary("math/geometry", kGeometryLibrary);
}

}  // namespace detail
}  // namespace rscript
