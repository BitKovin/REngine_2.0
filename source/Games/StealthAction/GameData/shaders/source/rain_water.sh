// How rain water looks, shared by all rain shaders. A drop is a tiny lens: it shows the wide view around it, so its
// brightness follows the scene, on a pale wall by day as well as in a dark street. The view is last frame's picture
// (RainDrawCommand). The includer declares SAMPLER2D(s_lastFrame, n).

uniform vec4 u_rainWater;   // x = brightness of the view in the water, y = darkness of its rim,
                            // z = share of the alpha left in a bright scene

#define DAY_FROM 0.22       // brightness of the view where daylight begins and where it is full
#define DAY_FULL 0.42
#define DAY_CAP 0.6         // no spot of it counts as brighter
#define FILM_ALPHA 5.5      // splashes are thin: their atlases' alpha is lifted by this
#define BRIGHT_SIDE 0.5     // how far the brighter side wins over the mean of both: light shines through a drop

vec2 rainScreenUv(vec2 ndc)
{
#if BGFX_SHADER_LANGUAGE_GLSL
    // OpenGL render targets are stored bottom-up, so NDC's +Y-up already matches the texture's +V.
    return ndc * vec2(0.5, 0.5) + 0.5;
#else
    // D3D/Metal/Vulkan render targets are stored top-down, so NDC's +Y-up is inverted.
    return ndc * vec2(0.5, -0.5) + 0.5;
#endif
}

vec3 rainScene(vec2 uv)
{
    return min(texture2DLod(s_lastFrame, clamp(uv, 0.002, 0.998), 0.0).rgb, vec3_splat(1.5));
}

float rainLum(vec3 c) { return dot(c, vec3(0.30, 0.59, 0.11)); }

// The background beside the water, not through it: reading its own last frame would feed back.
vec3 rainBehind(vec2 uv)
{
    vec3 c = rainScene(uv + vec2(0.014, 0.0)) + rainScene(uv - vec2(0.014, 0.0))
           + rainScene(uv + vec2(0.009, 0.025)) + rainScene(uv - vec2(0.009, 0.025));
    return min(c * 0.25, vec3_splat(1.0));
}

// Every streak and splash sees other spots of the view around it. With the same spots for all, the outline of a dark
// building would show again in the rain beside it, as a darker shape. code = any whole number of its own.
vec2 rainGaze(float code) { return fract(code * vec2(0.6180340, 0.7548777) + 0.5); }

// The same for sprites: the emitters add the code to U, whole atlases to the right (RainSprite::WithGaze).
vec2 rainSpriteGaze(float u) { return rainGaze(floor(u)); }

// Four spots of the view, two above and two below, as one: more of the sky above than of the ground.
vec3 rainSmear(vec3 aboveL, vec3 aboveR, vec3 belowL, vec3 belowR)
{
    vec3 above = mix((aboveL + aboveR) * 0.5, max(aboveL, aboveR), BRIGHT_SIDE);
    vec3 below = mix((belowL + belowR) * 0.5, max(belowL, belowR), BRIGHT_SIDE);
    return above * 0.65 + below * 0.35;
}

// The wide view a falling drop smears together, and its alpha's factor for it: rain hardly shows in daylight. That goes
// by the same view, capped so that one lamp-lit wall at night does not count as day.
void rainView(vec2 uv, vec2 gaze, out vec3 seen, out float strength)
{
    vec2 other = vec2_splat(1.0) - gaze;
#if BGFX_SHADER_LANGUAGE_GLSL
    float up = 1.0;
#else
    float up = -1.0;
#endif
    vec3 aboveL = rainScene(uv + vec2(-0.02 - 0.24 * gaze.x, (0.12 + 0.28 * gaze.y) * up));
    vec3 aboveR = rainScene(uv + vec2(0.02 + 0.24 * other.x, (0.12 + 0.28 * other.y) * up));
    vec3 belowL = rainScene(uv + vec2(-0.02 - 0.16 * gaze.y, -(0.06 + 0.20 * other.x) * up));
    vec3 belowR = rainScene(uv + vec2(0.02 + 0.16 * other.y, -(0.06 + 0.20 * gaze.x) * up));
    seen = rainSmear(aboveL, aboveR, belowL, belowR);
    vec3 cap = vec3_splat(DAY_CAP);
    float day = rainLum(rainSmear(min(aboveL, cap), min(aboveR, cap), min(belowL, cap), min(belowR, cap)));
    strength = mix(1.0, u_rainWater.z, smoothstep(DAY_FROM, DAY_FULL, day));
}

// The water of a falling streak: seen = the view in it (rainView), lit = the lamp and sky light on it.
vec3 rainWater(vec3 seen, vec3 lit) { return seen * u_rainWater.x + lit * (0.5 / (1.0 + rainLum(lit))); }

// Splashing water: a thin film that darkens the ground, dense = 1 where it catches the light. On dark ground the
// light on it shows instead. seen = the view in it (rainView).
vec3 rainFilm(vec2 uv, vec3 lit, float dense, vec3 seen)
{
    vec3 behind = rainBehind(uv);
    float l = rainLum(lit);
    vec3 glint = max(behind * 2.0, seen * 1.3) + lit * (0.2 / (1.0 + l));
    vec3 glow = lit * (1.1 / (1.0 + 1.5 * l)) * exp(-3.0 * rainLum(behind));
    return mix(behind * (1.0 - 0.9 * u_rainWater.y), glint, dense) + glow;
}
