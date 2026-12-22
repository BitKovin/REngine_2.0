// How rain water looks, shared by all rain shaders. A drop is a tiny lens: it shows the wide view around it, so its
// brightness follows the scene, on a pale wall by day as well as in a dark street. The view is last frame's picture
// (RainDrawCommand). The includer declares SAMPLER2D(s_lastFrame, n).

uniform vec4 u_rainWater;   // x = brightness of the view in the water, y = darkness of its rim,
                            // z = share of the alpha left in a bright scene

#define DAY_FROM 0.22       // brightness of the view where daylight begins and where it is full
#define DAY_FULL 0.42
#define FILM_ALPHA 5.5      // splashes are thin: their atlases' alpha is lifted by this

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

// The wide view a falling drop smears together, more of the sky above than of the ground below. top caps each sample.
vec3 rainSeenCapped(vec2 uv, float top)
{
    vec3 cap = vec3_splat(top);
#if BGFX_SHADER_LANGUAGE_GLSL
    float up = 1.0;
#else
    float up = -1.0;
#endif
    vec3 above = min(rainScene(uv + vec2(-0.12, 0.30 * up)), cap) + min(rainScene(uv + vec2(0.12, 0.22 * up)), cap);
    vec3 below = min(rainScene(uv + vec2(-0.08, -0.20 * up)), cap) + min(rainScene(uv + vec2(0.08, -0.12 * up)), cap);
    return above * 0.325 + below * 0.175;
}

vec3 rainSeen(vec2 uv) { return rainSeenCapped(uv, 1.5); }

// Alpha factor: rain hardly shows in daylight. Goes by the wide view, capped so that
// one lamp-lit wall at night does not count as day.
float rainStrength(vec2 uv)
{
    return mix(1.0, u_rainWater.z, smoothstep(DAY_FROM, DAY_FULL, rainLum(rainSeenCapped(uv, 0.6))));
}

// A falling streak: core = 1 in its bright middle, 0 at its dark rim. lit is the lamp and sky light on it.
vec3 rainStreak(vec2 uv, vec3 lit, float core)
{
    vec3 water = rainSeen(uv) * u_rainWater.x + lit * (0.5 / (1.0 + rainLum(lit)));
    if (core >= 1.0)
        return water;
    return mix(rainBehind(uv) * (1.0 - u_rainWater.y), water, core);
}

// Splashing water: a thin film that darkens the ground, dense = 1 where it catches the light. On dark ground the
// light on it shows instead.
vec3 rainFilm(vec2 uv, vec3 lit, float dense)
{
    vec3 behind = rainBehind(uv);
    float l = rainLum(lit);
    vec3 glint = max(behind * 2.0, rainSeen(uv) * 1.3) + lit * (0.2 / (1.0 + l));
    vec3 glow = lit * (1.1 / (1.0 + 1.5 * l)) * exp(-3.0 * rainLum(behind));
    return mix(behind * (1.0 - 0.9 * u_rainWater.y), glint, dense) + glow;
}
