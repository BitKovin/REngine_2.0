// rscript_stdlib_convention.cpp - MathConvention and the convention-dependent standard libraries.
//
// <math>, <math/convention>, <math/quaternion> and <math/matrix> are generated from the host's MathConvention (rscript.h), so the
// same script API fits any engine's 3D space: handedness, which axis is up/forward, angle unit, rotation sense, Euler order,
// row- or column-vector matrices, clip depth range. Everything here produces rscript source text; nothing runs at script time.
#include "../rscript.h"

#include <charconv>
#include <cmath>
#include <functional>
#include <string>

namespace rscript {

// ---------------------------------------------------------------------------
// MathConvention
// ---------------------------------------------------------------------------
namespace {

float Dot3(const MathConvention::Axis& a, const MathConvention::Axis& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
MathConvention::Axis Cross3(const MathConvention::Axis& a, const MathConvention::Axis& b) {
    MathConvention::Axis r;
    r.x = a.y * b.z - a.z * b.y;
    r.y = a.z * b.x - a.x * b.z;
    r.z = a.x * b.y - a.y * b.x;
    return r;
}
std::string AxisName(const MathConvention::Axis& a) {
    const float eps = 1e-6f;
    auto one = [&](float v, float s) { return std::fabs(v - s) < eps; };
    if (one(a.x, 1)) return "+x";
    if (one(a.x, -1)) return "-x";
    if (one(a.y, 1)) return "+y";
    if (one(a.y, -1)) return "-y";
    if (one(a.z, 1)) return "+z";
    if (one(a.z, -1)) return "-z";
    char buf[96];
    std::snprintf(buf, sizeof buf, "(%.4g,%.4g,%.4g)", static_cast<double>(a.x), static_cast<double>(a.y), static_cast<double>(a.z));
    return buf;
}

}  // namespace

bool MathConvention::Validate(std::string& error) const {
    const float eps = 1e-4f;
    const Axis* axes[3] = {&right, &up, &forward};
    const char* names[3] = {"right", "up", "forward"};
    for (int i = 0; i < 3; ++i) {
        float len = std::sqrt(Dot3(*axes[i], *axes[i]));
        if (!(std::fabs(len - 1.0f) <= eps)) { error = std::string("math convention: '") + names[i] + "' must be a unit vector"; return false; }
    }
    if (std::fabs(Dot3(right, up)) > eps || std::fabs(Dot3(right, forward)) > eps || std::fabs(Dot3(up, forward)) > eps) {
        error = "math convention: right, up and forward must be mutually perpendicular";
        return false;
    }
    return true;
}

float MathConvention::Handedness() const { return Dot3(right, Cross3(up, forward)) > 0 ? 1.0f : -1.0f; }

std::string MathConvention::Describe() const {
    static const char* const euler[] = {"xyz", "xzy", "yxz", "yzx", "zxy", "zyx"};
    std::string s = "right=" + AxisName(right) + " up=" + AxisName(up) + " forward=" + AxisName(forward);
    s += angles == AngleUnit::Radians ? " radians" : " degrees";
    s += rotation == RotationSense::Standard ? " standard" : " reversed";
    s += std::string(" ") + euler[static_cast<int>(eulerOrder)];
    s += matrices == MatrixLayout::ColumnVectors ? " column-vectors" : " row-vectors";
    s += clipDepth == ClipDepth::MinusOneToOne ? " clip=-1..1" : " clip=0..1";
    s += viewForward == ViewForward::NegativeZ ? " view=-z" : " view=+z";
    return s;
}

MathConvention MathConvention::RightHandedYUp() { return MathConvention(); }
MathConvention MathConvention::LeftHandedYUp() {
    MathConvention c;
    c.forward = Axis{0, 0, 1};
    c.viewForward = ViewForward::PositiveZ;
    return c;
}
MathConvention MathConvention::RightHandedZUp() {
    MathConvention c;
    c.right = Axis{1, 0, 0};
    c.up = Axis{0, 0, 1};
    c.forward = Axis{0, 1, 0};
    return c;
}
MathConvention MathConvention::LeftHandedZUp() {
    MathConvention c;
    c.right = Axis{0, 1, 0};
    c.up = Axis{0, 0, 1};
    c.forward = Axis{1, 0, 0};
    c.viewForward = ViewForward::PositiveZ;
    return c;
}

// ---------------------------------------------------------------------------
// Source generation
// ---------------------------------------------------------------------------
namespace {

std::string Lit(double v) {   // an rscript float literal
    char buf[48];
    auto r = std::to_chars(buf, buf + sizeof buf, v, std::chars_format::general, 9);
    std::string s(buf, r.ptr);
    if (s.find_first_of(".eEni") == std::string::npos) s += ".0";
    return s;
}
std::string Vec3Lit(const MathConvention::Axis& a) {
    return "vec3(" + Lit(static_cast<double>(a.x)) + ", " + Lit(static_cast<double>(a.y)) + ", " + Lit(static_cast<double>(a.z)) + ")";
}

const char* const kMathBase = R"RS(#pragma once
// Standard math library: constants and scalar helpers (written in rscript itself).
const float PI = 3.14159265358979323846;
const double PI_D = 3.14159265358979323846;
const float TAU = 6.28318530717958647692;
const float DEG2RAD = 0.017453292519943295;
const float RAD2DEG = 57.29577951308232;

pure int32 Abs(int32 v) { if (v < 0) { return -v; } return v; }
pure float Abs(float v) { if (v < 0.0) { return -v; } return v; }
pure double Abs(double v) { if (v < 0.0) { return -v; } return v; }

pure int32 Min(int32 a, int32 b) { if (a < b) { return a; } return b; }
pure float Min(float a, float b) { if (a < b) { return a; } return b; }
pure double Min(double a, double b) { if (a < b) { return a; } return b; }
pure int32 Max(int32 a, int32 b) { if (a > b) { return a; } return b; }
pure float Max(float a, float b) { if (a > b) { return a; } return b; }
pure double Max(double a, double b) { if (a > b) { return a; } return b; }

pure int32 Clamp(int32 v, int32 lo, int32 hi) { if (v < lo) { return lo; } if (v > hi) { return hi; } return v; }
pure float Clamp(float v, float lo, float hi) { if (v < lo) { return lo; } if (v > hi) { return hi; } return v; }
pure double Clamp(double v, double lo, double hi) { if (v < lo) { return lo; } if (v > hi) { return hi; } return v; }

pure int64 Abs(int64 v) { if (v < 0) { return -v; } return v; }
pure int64 Min(int64 a, int64 b) { if (a < b) { return a; } return b; }
pure int64 Max(int64 a, int64 b) { if (a > b) { return a; } return b; }
pure int64 Clamp(int64 v, int64 lo, int64 hi) { if (v < lo) { return lo; } if (v > hi) { return hi; } return v; }
pure uint32 Min(uint32 a, uint32 b) { if (a < b) { return a; } return b; }
pure uint32 Max(uint32 a, uint32 b) { if (a > b) { return a; } return b; }
pure uint32 Clamp(uint32 v, uint32 lo, uint32 hi) { if (v < lo) { return lo; } if (v > hi) { return hi; } return v; }
pure uint64 Min(uint64 a, uint64 b) { if (a < b) { return a; } return b; }
pure uint64 Max(uint64 a, uint64 b) { if (a > b) { return a; } return b; }
pure uint64 Clamp(uint64 v, uint64 lo, uint64 hi) { if (v < lo) { return lo; } if (v > hi) { return hi; } return v; }

pure float Saturate(float v) { return Clamp(v, 0.0, 1.0); }
pure float Lerp(float a, float b, float t) { return a + (b - a) * t; }
pure double Lerp(double a, double b, double t) { return a + (b - a) * t; }
)RS";

std::string MathSource(const MathConvention& c) {
    const bool deg = c.angles == MathConvention::AngleUnit::Degrees;
    std::string s = kMathBase;
    s += "\n// ---- convention-dependent angle constants (chosen by the host, see MathConvention) ----\n";
    s += "// Angles crossing the library API are in these units; Sin/Cos/... and PI/TAU always work in radians.\n";
    s += std::string("const float ANGLE_TO_RAD = ") + (deg ? "0.017453292519943295" : "1.0") + ";   // multiply an API angle to get radians\n";
    s += std::string("const float RAD_TO_ANGLE = ") + (deg ? "57.29577951308232" : "1.0") + ";   // multiply radians to get an API angle\n";
    s += std::string("const float HALF_TURN = ") + (deg ? "180.0" : "3.14159265358979323846") + ";\n";
    s += std::string("const float FULL_TURN = ") + (deg ? "360.0" : "6.28318530717958647692") + ";\n";
    s += std::string("const float ROT_SIGN = ") + (c.rotation == MathConvention::RotationSense::Standard ? "1.0" : "-1.0") + ";   // -1 when positive angles are reversed\n";
    s += "pure float AngleToRadians(float angle) { return angle * ANGLE_TO_RAD; }\n";
    s += "pure float AngleFromRadians(float radians) { return radians * RAD_TO_ANGLE; }\n";
    return s;
}

std::string ConventionSource(const MathConvention& c) {
    std::string s = "#pragma once\n// <math/convention>: the host's coordinate convention as script-visible values.\n#include <math>\n#include <math/vector>\n\n";
    s += "// +1 for a left-handed frame (right . (up x forward) > 0), -1 for a right-handed one.\n";
    s += "const float HANDEDNESS = " + Lit(static_cast<double>(c.Handedness())) + ";\n";
    s += "pure vec3 WorldRight() { return " + Vec3Lit(c.right) + "; }\n";
    s += "pure vec3 WorldUp() { return " + Vec3Lit(c.up) + "; }\n";
    s += "pure vec3 WorldForward() { return " + Vec3Lit(c.forward) + "; }\n";
    s += "pure vec3 WorldLeft() { return -WorldRight(); }\n";
    s += "pure vec3 WorldDown() { return -WorldUp(); }\n";
    s += "pure vec3 WorldBack() { return -WorldForward(); }\n";
    return s;
}

// Euler extraction snippets keyed by the *reversed* order (R = A * B * C written left to right, element names m<row><col>).
const char* EulerExtraction(const char* threeOrder) {
    std::string o = threeOrder;
    if (o == "XYZ") return "    y = Asin(Clamp(m13, -1.0, 1.0));\n    if (Abs(m13) < 0.9999999) { x = Atan2(-m23, m33); z = Atan2(-m12, m11); } else { x = Atan2(m32, m22); z = 0.0; }\n";
    if (o == "YXZ") return "    x = Asin(-Clamp(m23, -1.0, 1.0));\n    if (Abs(m23) < 0.9999999) { y = Atan2(m13, m33); z = Atan2(m21, m22); } else { y = Atan2(-m31, m11); z = 0.0; }\n";
    if (o == "ZXY") return "    x = Asin(Clamp(m32, -1.0, 1.0));\n    if (Abs(m32) < 0.9999999) { y = Atan2(-m31, m33); z = Atan2(-m12, m22); } else { y = 0.0; z = Atan2(m21, m11); }\n";
    if (o == "ZYX") return "    y = Asin(-Clamp(m31, -1.0, 1.0));\n    if (Abs(m31) < 0.9999999) { x = Atan2(m32, m33); z = Atan2(m21, m11); } else { x = 0.0; z = Atan2(-m12, m22); }\n";
    if (o == "YZX") return "    z = Asin(Clamp(m21, -1.0, 1.0));\n    if (Abs(m21) < 0.9999999) { x = Atan2(-m23, m22); y = Atan2(-m31, m11); } else { x = 0.0; y = Atan2(m13, m33); }\n";
    return "    z = Asin(-Clamp(m12, -1.0, 1.0));\n    if (Abs(m12) < 0.9999999) { x = Atan2(m32, m22); y = Atan2(m13, m11); } else { x = Atan2(-m23, m33); y = 0.0; }\n";   // XZY
}

std::string QuaternionSource(const MathConvention& c) {
    static const char* const orders[] = {"XYZ", "XZY", "YXZ", "YZX", "ZXY", "ZYX"};
    std::string order = orders[static_cast<int>(c.eulerOrder)];        // application order: first letter is applied first
    std::string rev(order.rbegin(), order.rend());                      // the written product Rc * Rb * Ra
    auto rot = [&](char axis) { return std::string("QuatRotation") + axis + "(e." + static_cast<char>(axis - 'X' + 'x') + ")"; };
    std::string euler = "    return " + rot(rev[0]) + " * " + rot(rev[1]) + " * " + rot(rev[2]) + ";\n";

    std::string s = R"RS(#pragma once
// <math/quaternion>: unit quaternions for rotations, in the host's math convention (see MathConvention).
// Components (x, y, z, w), w is the scalar part, Hamilton product. `q * v` rotates a vector; `a * b` applies b first.
// Angles are in the convention's unit and sense. A zero-initialised `quat()` is NOT a rotation: use QuatIdentity().
// Local axes of a rotation are WorldRight()/WorldUp()/WorldForward() rotated by it (QuatRight/QuatUp/QuatForward).
#include <math>
#include <math/vector>
#include <math/convention>

struct quat { float x; float y; float z; float w; };

pure quat QuatIdentity() { return quat(0.0, 0.0, 0.0, 1.0); }

pure quat operator*(quat a, quat b) {
    return quat(a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
                a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
                a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z);
}
pure vec3 operator*(quat q, vec3 v) {
    vec3 u = vec3(q.x, q.y, q.z);
    vec3 t = Cross(u, v) * 2.0;
    return v + t * q.w + Cross(u, t);
}
pure quat operator-(quat q) { return quat(-q.x, -q.y, -q.z, -q.w); }

pure float Dot(quat a, quat b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
pure float LengthSq(quat q) { return Dot(q, q); }
pure float Length(quat q) { return Sqrt(Dot(q, q)); }
// A degenerate (zero or non-finite) quaternion normalises to the identity.
pure quat Normalize(quat q) {
    float l = Length(q);
    if (l > 0.0 && IsFinite(l)) { float s = 1.0 / l; return quat(q.x * s, q.y * s, q.z * s, q.w * s); }
    return QuatIdentity();
}
pure quat Conjugate(quat q) { return quat(-q.x, -q.y, -q.z, q.w); }
pure quat Inverse(quat q) {
    float d = Dot(q, q);
    if (d > 0.0) { float s = 1.0 / d; return quat(-q.x * s, -q.y * s, -q.z * s, q.w * s); }
    return QuatIdentity();
}

// Rotation by `angle` about `axis` (need not be normalised; a zero axis gives the identity).
pure quat QuatAxisAngle(vec3 axis, float angle) {
    float l = Length(axis);
    if (l <= 0.0) { return QuatIdentity(); }
    float h = angle * ANGLE_TO_RAD * ROT_SIGN * 0.5;
    float s = Sin(h) / l;
    return quat(axis.x * s, axis.y * s, axis.z * s, Cos(h));
}
pure quat QuatRotationX(float angle) { return QuatAxisAngle(vec3(1.0, 0.0, 0.0), angle); }
pure quat QuatRotationY(float angle) { return QuatAxisAngle(vec3(0.0, 1.0, 0.0), angle); }
pure quat QuatRotationZ(float angle) { return QuatAxisAngle(vec3(0.0, 0.0, 1.0), angle); }

// Rotation angle in [0, FULL_TURN] and the (unit) axis it turns about (QuatAxisAngle(QuatAxis(q), QuatAngle(q)) == q).
// The axis of a zero rotation is +X.
pure float QuatAngle(quat q) {
    q = Normalize(q);
    return 2.0 * Acos(Clamp(q.w, -1.0, 1.0)) * RAD_TO_ANGLE;
}
pure vec3 QuatAxis(quat q) {
    q = Normalize(q);
    float s = Sqrt(Max(0.0, 1.0 - q.w * q.w));
    if (s < 0.000001) { return vec3(1.0, 0.0, 0.0); }
    return vec3(q.x, q.y, q.z) * (ROT_SIGN / s);
}

)RS";
    s += "// Euler angles as vec3(x, y, z): rotations about the X, Y and Z axes applied in the order " + order + " (first letter first).\n";
    s += "pure quat QuatFromEuler(vec3 e) {\n" + euler + "}\n";
    s += "// Inverse of QuatFromEuler. The middle angle is in [-HALF_TURN/2, HALF_TURN/2]; at gimbal lock the first free angle is 0.\n";
    s += "pure vec3 QuatToEuler(quat q) {\n    q = Normalize(q);\n";
    s += "    float m11 = 1.0 - 2.0 * (q.y * q.y + q.z * q.z);\n    float m12 = 2.0 * (q.x * q.y - q.w * q.z);\n    float m13 = 2.0 * (q.x * q.z + q.w * q.y);\n";
    s += "    float m21 = 2.0 * (q.x * q.y + q.w * q.z);\n    float m22 = 1.0 - 2.0 * (q.x * q.x + q.z * q.z);\n    float m23 = 2.0 * (q.y * q.z - q.w * q.x);\n";
    s += "    float m31 = 2.0 * (q.x * q.z - q.w * q.y);\n    float m32 = 2.0 * (q.y * q.z + q.w * q.x);\n    float m33 = 1.0 - 2.0 * (q.x * q.x + q.y * q.y);\n";
    s += "    float x = 0.0;\n    float y = 0.0;\n    float z = 0.0;\n";
    s += EulerExtraction(rev.c_str());
    s += "    float k = RAD_TO_ANGLE * ROT_SIGN;\n    return vec3(x * k, y * k, z * k);\n}\n\n";
    s += R"RS(pure vec3 QuatRight(quat q) { return q * WorldRight(); }
pure vec3 QuatUp(quat q) { return q * WorldUp(); }
pure vec3 QuatForward(quat q) { return q * WorldForward(); }

// The rotation that maps +X, +Y, +Z to the given orthonormal vectors (the columns of its rotation matrix).
pure quat QuatFromBasis(vec3 x, vec3 y, vec3 z) {
    float m00 = x.x; float m10 = x.y; float m20 = x.z;
    float m01 = y.x; float m11 = y.y; float m21 = y.z;
    float m02 = z.x; float m12 = z.y; float m22 = z.z;
    float trace = m00 + m11 + m22;
    if (trace > 0.0) {
        float s = Sqrt(trace + 1.0) * 2.0;
        return Normalize(quat((m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, s * 0.25));
    }
    if (m00 > m11 && m00 > m22) {
        float s = Sqrt(1.0 + m00 - m11 - m22) * 2.0;
        return Normalize(quat(s * 0.25, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s));
    }
    if (m11 > m22) {
        float s = Sqrt(1.0 + m11 - m00 - m22) * 2.0;
        return Normalize(quat((m01 + m10) / s, s * 0.25, (m12 + m21) / s, (m02 - m20) / s));
    }
    float s = Sqrt(1.0 + m22 - m00 - m11) * 2.0;
    return Normalize(quat((m02 + m20) / s, (m12 + m21) / s, s * 0.25, (m10 - m01) / s));
}

// The rotation that points the local forward axis along `forward` with the local up axis as close to `up` as possible,
// in the host's convention (so the result is the identity for forward = WorldForward(), up = WorldUp()).
// A zero forward gives the identity; a forward parallel to `up` picks some perpendicular up.
pure quat QuatLookRotation(vec3 forward, vec3 up) {
    float fl = Length(forward);
    if (fl <= 0.0) { return QuatIdentity(); }
    vec3 f = forward / fl;
    if (LengthSq(Cross(up, f)) < 0.0000000001) {
        if (Abs(Dot(f, WorldUp())) < 0.9) { up = WorldUp(); } else { up = WorldRight(); }
    }
    vec3 r = Normalize(Cross(up, f) * HANDEDNESS);
    vec3 u = Cross(f, r) * HANDEDNESS;
    vec3 R = WorldRight();
    vec3 U = WorldUp();
    vec3 F = WorldForward();
    return QuatFromBasis(r * R.x + u * U.x + f * F.x, r * R.y + u * U.y + f * F.y, r * R.z + u * U.z + f * F.z);
}

// Shortest-arc rotation taking direction `from` to direction `to`.
pure quat QuatFromTo(vec3 from, vec3 to) {
    vec3 a = Normalize(from);
    vec3 b = Normalize(to);
    if (LengthSq(a) == 0.0 || LengthSq(b) == 0.0) { return QuatIdentity(); }
    float d = Dot(a, b);
    if (d > 0.999999) { return QuatIdentity(); }
    if (d < -0.999999) {
        vec3 axis = Cross(vec3(1.0, 0.0, 0.0), a);
        if (LengthSq(axis) < 0.000001) { axis = Cross(vec3(0.0, 1.0, 0.0), a); }
        return QuatAxisAngle(axis, HALF_TURN);
    }
    vec3 c = Cross(a, b);
    return Normalize(quat(c.x, c.y, c.z, 1.0 + d));
}

pure quat Lerp(quat a, quat b, float t) {
    float s = 1.0;
    if (Dot(a, b) < 0.0) { s = -1.0; }
    return Normalize(quat(a.x + (b.x * s - a.x) * t, a.y + (b.y * s - a.y) * t, a.z + (b.z * s - a.z) * t, a.w + (b.w * s - a.w) * t));
}
// Spherical interpolation along the shortest arc; falls back to a normalised lerp for nearly equal rotations.
pure quat Slerp(quat a, quat b, float t) {
    float d = Dot(a, b);
    quat bb = b;
    if (d < 0.0) { bb = -b; d = -d; }
    if (d > 0.9995) { return Lerp(a, bb, t); }
    float theta = Acos(Clamp(d, -1.0, 1.0));
    float sinTheta = Sin(theta);
    float wa = Sin((1.0 - t) * theta) / sinTheta;
    float wb = Sin(t * theta) / sinTheta;
    return Normalize(quat(a.x * wa + bb.x * wb, a.y * wa + bb.y * wb, a.z * wa + bb.z * wb, a.w * wa + bb.w * wb));
}
// Angle between two rotations, 0 .. HALF_TURN.
pure float Angle(quat a, quat b) {
    float d = Abs(Dot(Normalize(a), Normalize(b)));
    return 2.0 * Acos(Clamp(d, 0.0, 1.0)) * RAD_TO_ANGLE;
}
// Rotates `from` towards `to` by at most maxAngle.
pure quat RotateTowards(quat from, quat to, float maxAngle) {
    float a = Angle(from, to);
    if (a <= 0.0) { return to; }
    return Slerp(from, to, Min(1.0, maxAngle / a));
}
// Rotation-aware comparison: q and -q are the same rotation.
pure bool NearlyEqual(quat a, quat b, float eps) { return Abs(Dot(Normalize(a), Normalize(b))) >= 1.0 - eps; }
)RS";
    return s;
}

// ---- <math/matrix> -----------------------------------------------------------------------------------------------
// Every definition works on the logical matrix L (L * v transforms a column vector). Column-vector layout stores L as columns
// c0..c3; row-vector layout stores the same numbers as rows r0..r3 of M = L^T (v' = v * M), so memory is identical and only the
// field names and the operators differ.
class MatGen {
public:
    explicit MatGen(const MathConvention& c) : rows_(c.matrices == MathConvention::MatrixLayout::RowVectors), c_(c) {}

    std::string Source() {
        std::string s = "#pragma once\n// <math/matrix>: mat3 and mat4 in the host's convention (see MathConvention).\n";
        s += rows_ ? "// Row vectors: v' = v * M, mat3/mat4 are structs of rows r0..r3 (row-major), `a * b` applies a first.\n"
                   : "// Column vectors: v' = M * v, mat3/mat4 are structs of columns c0..c3 (column-major), `a * b` applies b first.\n";
        s += "// Named functions (Mat4TRS, TransformPoint, Inverse, ...) mean the same in every convention.\n";
        s += "#include <math>\n#include <math/vector>\n#include <math/quaternion>\n#include <math/convention>\n\n";
        s += Mat(3) + Extra3();
        s += Mat(4) + Extra4();
        return s;
    }

private:
    bool rows_;
    const MathConvention& c_;
    static std::string N(int n) { return std::to_string(n); }
    static char Comp(int i) { return "xyzw"[i]; }
    std::string Field(int i) const { return std::string(rows_ ? "r" : "c") + N(i); }
    // Element (row r, column c) of the logical matrix L held by variable `var`.
    std::string Elem(const std::string& var, int r, int c) const { return var + "." + Field(c) + "." + Comp(r); }
    // matN built from the elements E(r, c) of its logical matrix.
    std::string Build(int n, const std::function<std::string(int, int)>& E) const {
        std::string s = "mat" + N(n) + "(";
        for (int c = 0; c < n; ++c) {
            s += "vec" + N(n) + "(";
            for (int r = 0; r < n; ++r) { s += E(r, c); if (r + 1 < n) s += ", "; }
            s += ")";
            if (c + 1 < n) s += ", ";
        }
        return s + ")";
    }
    std::string Ident(int n) const { return Build(n, [](int r, int c) { return std::string(r == c ? "1.0" : "0.0"); }); }

    std::string Minor(int n, int i, int j) const {
        std::string args;
        for (int r = 0; r < n; ++r) {
            if (r == i) continue;
            for (int c = 0; c < n; ++c) {
                if (c == j) continue;
                if (!args.empty()) args += ", ";
                args += "a" + N(r) + N(c);
            }
        }
        return "Det" + N(n - 1) + "(" + args + ")";
    }
    std::string Locals(int n) const {
        std::string s;
        for (int r = 0; r < n; ++r)
            for (int c = 0; c < n; ++c) s += "    float a" + N(r) + N(c) + " = " + Elem("m", r, c) + ";\n";
        return s;
    }
    std::string Cofactors(int n, int onlyRow) const {
        std::string s;
        for (int i = 0; i < n; ++i) {
            if (onlyRow >= 0 && i != onlyRow) continue;
            for (int j = 0; j < n; ++j) s += "    float k" + N(i) + N(j) + " = " + (((i + j) % 2) ? "-" : "") + Minor(n, i, j) + ";\n";
        }
        return s;
    }

    std::string Mat(int n) const {
        const std::string T = "mat" + N(n), V = "vec" + N(n);
        std::string s = "struct " + T + " {";
        for (int i = 0; i < n; ++i) s += " " + V + " " + Field(i) + ";";
        s += " };\n\n";
        s += "pure " + T + " " + std::string("Mat") + N(n) + "Identity() { return " + Ident(n) + "; }\n";
        // L * v (internal helper, available in both layouts) and the layout's operators
        std::string mulv;
        for (int k = 0; k < n; ++k) { if (k) mulv += " + "; mulv += "m." + Field(k) + " * v." + Comp(k); }
        s += "pure " + V + " MulVec(" + T + " m, " + V + " v) { return " + mulv + "; }\n";
        if (!rows_) {
            s += "pure " + V + " operator*(" + T + " m, " + V + " v) { return MulVec(m, v); }\n";
            s += "pure " + T + " operator*(" + T + " a, " + T + " b) { return " + T + "(";
            for (int k = 0; k < n; ++k) { if (k) s += ", "; s += "MulVec(a, b." + Field(k) + ")"; }
            s += "); }\n";
        } else {
            s += "pure " + V + " operator*(" + V + " v, " + T + " m) { return MulVec(m, v); }\n";
            s += "pure " + T + " operator*(" + T + " a, " + T + " b) { return " + T + "(";
            for (int k = 0; k < n; ++k) { if (k) s += ", "; s += "MulVec(b, a." + Field(k) + ")"; }
            s += "); }\n";
        }
        s += "pure " + T + " operator*(" + T + " m, float s) { return " + T + "(";
        for (int k = 0; k < n; ++k) { if (k) s += ", "; s += "m." + Field(k) + " * s"; }
        s += "); }\n";
        s += "pure " + T + " Transpose(" + T + " m) { return " + Build(n, [&](int r, int c) { return Elem("m", c, r); }) + "; }\n";
        if (n == 3) s += "pure float Det2(float a, float b, float c, float d) { return a * d - b * c; }\n";
        else s += "pure float Det3(float a, float b, float c, float d, float e, float f, float g, float h, float i) {\n    return a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);\n}\n";
        std::string det;
        for (int j = 0; j < n; ++j) { if (j) det += " + "; det += "a0" + N(j) + " * k0" + N(j); }
        s += "pure float Determinant(" + T + " m) {\n" + Locals(n) + Cofactors(n, 0) + "    return " + det + ";\n}\n";
        s += "// The inverse, or None when the determinant is zero / not finite.\npure Option<" + T + "> TryInverse(" + T + " m) {\n" + Locals(n) + Cofactors(n, -1);
        s += "    float det = " + det + ";\n    if (det == 0.0 || !IsFinite(det)) { return None; }\n    float inv = 1.0 / det;\n";
        s += "    return Some(" + Build(n, [&](int r, int c) { return "k" + N(c) + N(r) + " * inv"; }) + ");\n}\n";
        std::string zero = T + "(";
        for (int k = 0; k < n; ++k) { if (k) zero += ", "; zero += V + "()"; }
        zero += ")";
        s += "// The inverse, or the zero matrix when singular (use TryInverse to tell the cases apart).\npure " + T + " Inverse(" + T + " m) { return TryInverse(m).ValueOr(" + zero + "); }\n";
        return s;
    }

    std::string Extra3() const {
        std::string s = "\n";
        s += "pure mat3 Mat3FromQuat(quat q) {\n    vec3 x = q * vec3(1.0, 0.0, 0.0);\n    vec3 y = q * vec3(0.0, 1.0, 0.0);\n    vec3 z = q * vec3(0.0, 0.0, 1.0);\n    return mat3(x, y, z);\n}\n";
        s += "pure mat3 Mat3Scale(vec3 s) { return mat3(vec3(s.x, 0.0, 0.0), vec3(0.0, s.y, 0.0), vec3(0.0, 0.0, s.z)); }\n";
        s += "pure mat3 Mat3RotationX(float angle) { return Mat3FromQuat(QuatRotationX(angle)); }\n";
        s += "pure mat3 Mat3RotationY(float angle) { return Mat3FromQuat(QuatRotationY(angle)); }\n";
        s += "pure mat3 Mat3RotationZ(float angle) { return Mat3FromQuat(QuatRotationZ(angle)); }\n";
        s += "// The rotation a (rotation-only) matrix represents.\npure quat QuatFromMat3(mat3 m) { return QuatFromBasis(m." + Field(0) + ", m." + Field(1) + ", m." + Field(2) + "); }\n";
        s += "pure vec3 TransformDirection(mat3 m, vec3 d) { return MulVec(m, d); }\n";
        s += "// 2D affine transforms in homogeneous coordinates (a point is vec3(x, y, 1)).\n";
        s += "pure mat3 Mat3Translation2D(vec2 t) { return mat3(vec3(1.0, 0.0, 0.0), vec3(0.0, 1.0, 0.0), vec3(t.x, t.y, 1.0)); }\n";
        s += "pure mat3 Mat3Scale2D(vec2 s) { return mat3(vec3(s.x, 0.0, 0.0), vec3(0.0, s.y, 0.0), vec3(0.0, 0.0, 1.0)); }\n";
        s += "pure mat3 Mat3Rotation2D(float angle) {\n    float a = angle * ANGLE_TO_RAD * ROT_SIGN;\n    float c = Cos(a);\n    float s = Sin(a);\n    return mat3(vec3(c, s, 0.0), vec3(-s, c, 0.0), vec3(0.0, 0.0, 1.0));\n}\n";
        s += "pure vec2 TransformPoint2D(mat3 m, vec2 p) { vec3 r = MulVec(m, vec3(p.x, p.y, 1.0)); return vec2(r.x, r.y); }\n";
        s += "pure vec2 TransformDirection2D(mat3 m, vec2 d) { vec3 r = MulVec(m, vec3(d.x, d.y, 0.0)); return vec2(r.x, r.y); }\n";
        return s;
    }

    std::string Extra4() const {
        const bool viewPlusZ = c_.viewForward == MathConvention::ViewForward::PositiveZ;
        const bool zeroOne = c_.clipDepth == MathConvention::ClipDepth::ZeroToOne;
        const std::string sgn = viewPlusZ ? "1.0" : "-1.0";
        std::string s = "\n";
        s += "pure mat4 Mat4FromMat3(mat3 m) {\n    return " + Build(4, [&](int r, int c) { return (r < 3 && c < 3) ? Elem("m", r, c) : std::string(r == c ? "1.0" : "0.0"); }) + ";\n}\n";
        s += "pure mat3 Mat3FromMat4(mat4 m) { return " + Build(3, [&](int r, int c) { return Elem("m", r, c); }) + "; }\n";
        s += "pure mat4 Mat4Translation(vec3 t) { return " + Build(4, [](int r, int c) {
            if (c == 3 && r < 3) return std::string("t.") + Comp(r);
            return std::string(r == c ? "1.0" : "0.0"); }) + "; }\n";
        s += "pure mat4 Mat4Scale(vec3 s) { return " + Build(4, [](int r, int c) {
            if (r == c && r < 3) return std::string("s.") + Comp(r);
            return std::string(r == c ? "1.0" : "0.0"); }) + "; }\n";
        s += "pure mat4 Mat4FromQuat(quat q) { return Mat4FromMat3(Mat3FromQuat(q)); }\n";
        s += "pure mat4 Mat4RotationX(float angle) { return Mat4FromQuat(QuatRotationX(angle)); }\n";
        s += "pure mat4 Mat4RotationY(float angle) { return Mat4FromQuat(QuatRotationY(angle)); }\n";
        s += "pure mat4 Mat4RotationZ(float angle) { return Mat4FromQuat(QuatRotationZ(angle)); }\n";
        s += "// Translation * Rotation * Scale: the scale applies first, then the rotation, then the translation.\n";
        s += "pure mat4 Mat4TRS(vec3 t, quat r, vec3 s) {\n    vec3 x = (r * vec3(1.0, 0.0, 0.0)) * s.x;\n    vec3 y = (r * vec3(0.0, 1.0, 0.0)) * s.y;\n    vec3 z = (r * vec3(0.0, 0.0, 1.0)) * s.z;\n    return " +
             Build(4, [](int r, int c) {
                 if (c == 3) return r < 3 ? std::string("t.") + Comp(r) : std::string("1.0");
                 if (r == 3) return std::string("0.0");
                 static const char* const col[3] = {"x", "y", "z"};
                 return std::string(col[c]) + "." + Comp(r); }) + ";\n}\n";
        s += "pure vec3 GetTranslation(mat4 m) { return vec3(" + Elem("m", 0, 3) + ", " + Elem("m", 1, 3) + ", " + Elem("m", 2, 3) + "); }\n";
        auto axis = [&](int c) { return "vec3(" + Elem("m", 0, c) + ", " + Elem("m", 1, c) + ", " + Elem("m", 2, c) + ")"; };
        s += "pure vec3 GetScale(mat4 m) { return vec3(Length(" + axis(0) + "), Length(" + axis(1) + "), Length(" + axis(2) + ")); }\n";
        s += "// The rotation of a matrix without shear (scale is divided out; a zero-scale axis gives the identity).\n";
        s += "pure quat GetRotation(mat4 m) {\n    vec3 s = GetScale(m);\n    if (s.x <= 0.0 || s.y <= 0.0 || s.z <= 0.0) { return QuatIdentity(); }\n    return QuatFromBasis(" + axis(0) + " / s.x, " + axis(1) + " / s.y, " + axis(2) + " / s.z);\n}\n";
        s += "// Affine transforms (the matrix's last logical row is assumed to be 0 0 0 1).\n";
        s += "pure vec3 TransformPoint(mat4 m, vec3 p) { return XYZ(MulVec(m, vec4(p.x, p.y, p.z, 1.0))); }\n";
        s += "pure vec3 TransformDirection(mat4 m, vec3 d) { return XYZ(MulVec(m, vec4(d.x, d.y, d.z, 0.0))); }\n";
        // view matrix: rows r, u, sgn*f (logical L); translation is minus each row dotted with the eye
        s += "// View matrix of a camera at `eye` looking at `target` with `up` as its up hint (world -> view). View space has +X right,\n";
        s += std::string("// +Y up and the camera looking along ") + (viewPlusZ ? "+Z" : "-Z") + " (MathConvention::viewForward).\n";
        s += "pure mat4 Mat4LookAt(vec3 eye, vec3 target, vec3 up) {\n    vec3 f = Normalize(target - eye);\n    vec3 r = Normalize(Cross(up, f) * HANDEDNESS);\n    vec3 u = Cross(f, r) * HANDEDNESS;\n    vec3 z = f * " + sgn + ";\n";
        s += "    return " + Build(4, [](int r, int c) {
            static const char* const row[3] = {"r", "u", "z"};
            if (r == 3) return std::string(c == 3 ? "1.0" : "0.0");
            if (c < 3) return std::string(row[r]) + "." + Comp(c);
            return std::string("-Dot(") + row[r] + ", eye)"; }) + ";\n}\n";
        // projections
        s += "// Perspective projection for the view space above. fovY is the vertical field of view in the convention's angle unit;\n";
        s += std::string("// the depth range is ") + (zeroOne ? "0..1" : "-1..1") + " (MathConvention::clipDepth).\n";
        std::string A = zeroOne ? "far / (far - near)" : "(far + near) / (far - near)";
        std::string B = zeroOne ? "-far * near / (far - near)" : "-2.0 * far * near / (far - near)";
        s += "pure mat4 Mat4Perspective(float fovY, float aspect, float near, float far) {\n    float f = 1.0 / Tan(fovY * ANGLE_TO_RAD * 0.5);\n    float a = " + sgn + " * (" + A + ");\n    float b = " + B + ";\n";
        s += "    return " + Build(4, [&](int r, int c) {
            if (r == 0 && c == 0) return std::string("f / aspect");
            if (r == 1 && c == 1) return std::string("f");
            if (r == 2 && c == 2) return std::string("a");
            if (r == 2 && c == 3) return std::string("b");
            if (r == 3 && c == 2) return sgn;
            return std::string("0.0"); }) + ";\n}\n";
        std::string zs = zeroOne ? "1.0 / (far - near)" : "2.0 / (far - near)";
        std::string zt = zeroOne ? "-near / (far - near)" : "-(far + near) / (far - near)";
        s += "pure mat4 Mat4Orthographic(float left, float right, float bottom, float top, float near, float far) {\n";
        s += "    return " + Build(4, [&](int r, int c) {
            if (r == 0 && c == 0) return std::string("2.0 / (right - left)");
            if (r == 0 && c == 3) return std::string("-(right + left) / (right - left)");
            if (r == 1 && c == 1) return std::string("2.0 / (top - bottom)");
            if (r == 1 && c == 3) return std::string("-(top + bottom) / (top - bottom)");
            if (r == 2 && c == 2) return sgn + " * (" + zs + ")";
            if (r == 2 && c == 3) return zt;
            if (r == 3 && c == 3) return std::string("1.0");
            return std::string("0.0"); }) + ";\n}\n";
        return s;
    }
};

}  // namespace

namespace detail {

void InstallMathLibraries(Engine& engine, const MathConvention& c) {
    engine.AddBuiltinLibrary("math", MathSource(c));
    engine.AddBuiltinLibrary("math/convention", ConventionSource(c));
    engine.AddBuiltinLibrary("math/quaternion", QuaternionSource(c));
    engine.AddBuiltinLibrary("math/matrix", MatGen(c).Source());
}

}  // namespace detail

bool Engine::SetMathConvention(const MathConvention& convention, std::string* error) {
    std::string err;
    if (!convention.Validate(err)) {
        if (error) *error = err;
        return false;
    }
    mathConvention_ = convention;
    ++configGeneration_;
    detail::InstallMathLibraries(*this, mathConvention_);
    return true;
}

}  // namespace rscript
