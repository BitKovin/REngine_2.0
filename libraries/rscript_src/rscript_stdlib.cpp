// rscript_stdlib.cpp - embedded standard libraries written in rscript itself (<math/random>, <math/interpolation>, ...)
// plus the few pure natives they are built on. Everything here is deterministic and platform independent.
#include "../rscript.h"

#include <cstdint>

namespace rscript {
namespace {

// SplitMix64 building blocks. Script integer arithmetic is overflow-checked, so the wrapping steps live here.
// The algorithm is frozen: a RandomStream saved by one version must continue identically in any later version.
// A different algorithm would have to be a different struct type.
uint64_t Rand64Advance(uint64_t state) { return state + 0x9E3779B97F4A7C15ull; }
uint64_t Rand64Mix(uint64_t z) {
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

const char* const kRandomLibrary = R"RS(#pragma once
// <math/random>: deterministic, explicitly seeded random streams (SplitMix64).
// A RandomStream is a plain value struct holding its complete generator state, so it is persisted by snapshots,
// copyable (a copy replays the same sequence) and usable from deterministic code. Any seed is valid, including 0.
//   RandomStream rng = RandomStream(12345);
//   int32 roll = NextInt(rng, 1, 7);
#include <math>
#include <math/vector>

struct RandomStream { uint64 state; };

deterministic uint64 NextU64(RandomStream& r) {
    r.state = Rand64Advance(r.state);
    return Rand64Mix(r.state);
}
deterministic uint32 NextU32(RandomStream& r) { return uint32(NextU64(r) >> 32); }
deterministic bool NextBool(RandomStream& r) { return (NextU64(r) >> 63) != 0; }

// Uniform in [0, n); n == 0 yields 0. Unbiased (rejection sampling).
deterministic uint64 NextBounded(RandomStream& r, uint64 n) {
    if (n == 0) { return 0; }
    uint64 threshold = (~n + 1) % n;
    while (true) {
        uint64 x = NextU64(r);
        if (x >= threshold) { return x % n; }
    }
    return 0;
}

// Uniform in [lo, hi). Returns lo when the range is empty.
deterministic int32 NextInt(RandomStream& r, int32 lo, int32 hi) {
    if (hi <= lo) { return lo; }
    uint64 n = uint64(int64(hi) - int64(lo));
    return int32(int64(lo) + int64(NextBounded(r, n)));
}
// Uniform in [0, n).
deterministic int32 NextInt(RandomStream& r, int32 n) { return NextInt(r, 0, n); }

// Uniform in [0, 1) with 24 / 53 random bits.
deterministic float NextFloat(RandomStream& r) { return float(NextU64(r) >> 40) * (1.0 / 16777216.0); }
deterministic double NextDouble(RandomStream& r) { return double(NextU64(r) >> 11) * (1.0 / 9007199254740992.0); }
deterministic float NextFloat(RandomStream& r, float lo, float hi) { return lo + (hi - lo) * NextFloat(r); }

// True with probability p (p <= 0 never, p >= 1 always).
deterministic bool Chance(RandomStream& r, float p) { return NextFloat(r) < p; }

// A new stream seeded from this one; the two sequences are independent for practical purposes.
deterministic RandomStream Split(RandomStream& r) { return RandomStream(NextU64(r)); }

// Uniformly distributed unit vectors.
deterministic vec2 NextUnitVec2(RandomStream& r) {
    float a = NextFloat(r) * 6.28318530717958647692;
    return vec2(Cos(a), Sin(a));
}
deterministic vec3 NextUnitVec3(RandomStream& r) {
    float z = NextFloat(r) * 2.0 - 1.0;
    float a = NextFloat(r) * 6.28318530717958647692;
    float s = Sqrt(Max(0.0, 1.0 - z * z));
    return vec3(s * Cos(a), s * Sin(a), z);
}
// Uniformly distributed inside the unit disc / ball.
deterministic vec2 NextInUnitCircle(RandomStream& r) {
    float rad = Sqrt(NextFloat(r));
    float a = NextFloat(r) * 6.28318530717958647692;
    return vec2(rad * Cos(a), rad * Sin(a));
}
deterministic vec3 NextInUnitSphere(RandomStream& r) {
    float rad = Pow(NextFloat(r), 1.0 / 3.0);
    return NextUnitVec3(r) * rad;
}
)RS";

const char* const kInterpolationLibrary = R"RS(#pragma once
// <math/interpolation>: scalar interpolation helpers, easing curves and smoothing. Angle helpers use the host's angle unit.
#include <math>

pure float InverseLerp(float a, float b, float v) { if (a == b) { return 0.0; } return (v - a) / (b - a); }
pure float Remap(float v, float inLo, float inHi, float outLo, float outHi) {
    return Lerp(outLo, outHi, InverseLerp(inLo, inHi, v));
}
pure float LerpClamped(float a, float b, float t) { return Lerp(a, b, Saturate(t)); }

// Cubic Hermite and quintic smoothing between two edges (0 below edge0, 1 above edge1).
pure float SmoothStep(float edge0, float edge1, float x) {
    float t = Saturate(InverseLerp(edge0, edge1, x));
    return t * t * (3.0 - 2.0 * t);
}
pure float SmootherStep(float edge0, float edge1, float x) {
    float t = Saturate(InverseLerp(edge0, edge1, x));
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
}

// Moves `current` towards `target` by at most maxDelta without overshooting.
pure float MoveTowards(float current, float target, float maxDelta) {
    float d = target - current;
    if (Abs(d) <= maxDelta) { return target; }
    if (d > 0.0) { return current + maxDelta; }
    return current - maxDelta;
}

// t wrapped into [0, length) and a triangle wave over [0, length].
pure float Repeat(float t, float length) {
    if (length <= 0.0) { return 0.0; }
    return t - Floor(t / length) * length;
}
pure float PingPong(float t, float length) {
    if (length <= 0.0) { return 0.0; }
    float m = Repeat(t, length * 2.0);
    return length - Abs(m - length);
}

// Shortest signed difference between two angles, in [-HALF_TURN, HALF_TURN] (angles use the host's unit: radians or degrees).
pure float DeltaAngle(float current, float target) {
    float d = Repeat(target - current, FULL_TURN);
    if (d > HALF_TURN) { d = d - FULL_TURN; }
    return d;
}
pure float LerpAngle(float a, float b, float t) { return a + DeltaAngle(a, b) * t; }
pure float MoveTowardsAngle(float current, float target, float maxDelta) {
    return current + MoveTowards(0.0, DeltaAngle(current, target), maxDelta);
}

pure float QuadraticBezier(float a, float b, float c, float t) {
    float u = 1.0 - t;
    return u * u * a + 2.0 * u * t * b + t * t * c;
}
pure float CubicBezier(float a, float b, float c, float d, float t) {
    float u = 1.0 - t;
    return u * u * u * a + 3.0 * u * u * t * b + 3.0 * u * t * t * c + t * t * t * d;
}

// Critically damped spring towards `target`. `velocity` is carried between calls by the caller.
float SmoothDamp(float current, float target, float& velocity, float smoothTime, float deltaTime) {
    float st = Max(0.0001, smoothTime);
    float omega = 2.0 / st;
    float x = omega * deltaTime;
    float e = 1.0 / (1.0 + x + 0.48 * x * x + 0.235 * x * x * x);
    float change = current - target;
    float temp = (velocity + omega * change) * deltaTime;
    velocity = (velocity - omega * temp) * e;
    float result = target + (change + temp) * e;
    if ((target - current > 0.0) == (result > target)) { result = target; velocity = 0.0; }
    return result;
}

// Easing curves: input t in [0, 1] (clamped), output 0 at t = 0 and 1 at t = 1 (Back/Elastic overshoot in between).
pure float EaseInQuad(float t) { t = Saturate(t); return t * t; }
pure float EaseOutQuad(float t) { t = Saturate(t); return 1.0 - (1.0 - t) * (1.0 - t); }
pure float EaseInOutQuad(float t) {
    t = Saturate(t);
    if (t < 0.5) { return 2.0 * t * t; }
    float u = -2.0 * t + 2.0;
    return 1.0 - u * u * 0.5;
}
pure float EaseInCubic(float t) { t = Saturate(t); return t * t * t; }
pure float EaseOutCubic(float t) { t = Saturate(t); float u = 1.0 - t; return 1.0 - u * u * u; }
pure float EaseInOutCubic(float t) {
    t = Saturate(t);
    if (t < 0.5) { return 4.0 * t * t * t; }
    float u = -2.0 * t + 2.0;
    return 1.0 - u * u * u * 0.5;
}
pure float EaseInSine(float t) { t = Saturate(t); return 1.0 - Cos(t * PI * 0.5); }
pure float EaseOutSine(float t) { t = Saturate(t); return Sin(t * PI * 0.5); }
pure float EaseInOutSine(float t) { t = Saturate(t); return -(Cos(PI * t) - 1.0) * 0.5; }
pure float EaseInExpo(float t) { t = Saturate(t); if (t <= 0.0) { return 0.0; } return Pow(2.0, 10.0 * t - 10.0); }
pure float EaseOutExpo(float t) { t = Saturate(t); if (t >= 1.0) { return 1.0; } return 1.0 - Pow(2.0, -10.0 * t); }
pure float EaseInBack(float t) {
    t = Saturate(t);
    return 2.70158 * t * t * t - 1.70158 * t * t;
}
pure float EaseOutBack(float t) {
    t = Saturate(t) - 1.0;
    return 1.0 + 2.70158 * t * t * t + 1.70158 * t * t;
}
pure float EaseOutBounce(float t) {
    t = Saturate(t);
    float n1 = 7.5625;
    float d1 = 2.75;
    if (t < 1.0 / d1) { return n1 * t * t; }
    if (t < 2.0 / d1) { t = t - 1.5 / d1; return n1 * t * t + 0.75; }
    if (t < 2.5 / d1) { t = t - 2.25 / d1; return n1 * t * t + 0.9375; }
    t = t - 2.625 / d1;
    return n1 * t * t + 0.984375;
}
pure float EaseInBounce(float t) { return 1.0 - EaseOutBounce(1.0 - Saturate(t)); }
pure float EaseOutElastic(float t) {
    t = Saturate(t);
    if (t <= 0.0) { return 0.0; }
    if (t >= 1.0) { return 1.0; }
    return Pow(2.0, -10.0 * t) * Sin((t * 10.0 - 0.75) * (TAU / 3.0)) + 1.0;
}
)RS";

}  // namespace

namespace detail {

void AddMathLibraries(Engine& engine);   // src/rscript_stdlib_math.cpp

// Called from Engine's constructor (runtime.cpp).
void AddStandardLibraries(Engine& engine) {
    const NativeInfo pure = NativeInfo::Pure();
    engine.RegisterFunction("Rand64Advance", &Rand64Advance, pure);
    engine.RegisterFunction("Rand64Mix", &Rand64Mix, pure);
    engine.AddBuiltinLibrary("math/random", kRandomLibrary);
    engine.AddBuiltinLibrary("math/interpolation", kInterpolationLibrary);
    AddMathLibraries(engine);
    engine.SetMathConvention(MathConvention());   // default: right-handed, Y up, -Z forward, radians (hosts may change it)
}

}  // namespace detail
}  // namespace rscript
