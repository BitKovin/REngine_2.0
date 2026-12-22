$input v_texcoord0, v_color0, v_normal, v_world, v_texcoord1, v_tangent, v_bitangent

#include <bgfx_shader.sh>

// The distant rain layers (RainLayerEmitter): ring segments around the camera. Per pixel: cross-fade with the
// neighbouring segments, cover (rain only above the column's surface), soft depth, and the three nested streak
// textures blended like three sheets on one quad.
SAMPLER2D(u_texture, 0);        // density level 0, rain_dist_d1
SAMPLER2D(depthTexture, 1);
SAMPLER2D(u_textureE2, 2);      // the extra streaks of level 1
SAMPLER2D(u_textureE3, 3);      // and of level 2
// Cover cascades (RainCoverImage): 64 x 64 torus of landing heights, under it the cover time each became known.
SAMPLER2D(s_coverMid, 4);
SAMPLER2D(s_coverCoarse, 5);
SAMPLER2D(s_lastFrame, 6);

uniform mat4 view;
uniform mat4 projection;
uniform mat4 viewProjectionInv;
uniform vec4 cameraPosition;
uniform vec4 u_rainCover;       // xy = cover slope, z = cover time, w = cell fade (s)
uniform vec4 u_rainLayer;       // x = layerAlpha times the sheets' mean fill, y = optical depth of the haze per unit
                                // of rho, z = first ring with streaks, the ones before it are haze alone,
                                // w = 1: the scene is stored as RG11B10F
uniform vec4 u_rainRings[16];   // x = angle between segments, y = 1 / tan of it, z = 1: coarse cascade, w = level fog

#include "rain_water.sh"

#define SEGMENT_STRIDE 8.0      // RainLayerEmitter kSegmentStride, kRingStride
#define RING_STRIDE 32.0
#define HAZE_LIGHT 0.50         // brightness of the haze, x the light in it
#define RING_SPAN 0.4           // a ring stands for the rain this share of its distance behind it (kRingRatio - 1)
#define ATLAS_TEXELS 1024.0
#define CASCADE_TEXELS 64.0
#define MID_CELL 2.0            // RainCover::MID_CELL, COARSE_CELL
#define COARSE_CELL 8.0
#define SOFT_GROUND 0.4         // m, rain fades in over this height above the surface
#define SOFT_CELL 0.25          // share of a cell over which it fades towards a more covered neighbour

// How open one cell is at height y: 0 below its surface, unknown or under a ceiling, and fading in after the cell
// became known.
float cellOpen(vec2 cell, float y, float coarse)
{
    vec2 uv = (mod(cell, CASCADE_TEXELS) + 0.5) / vec2(CASCADE_TEXELS, CASCADE_TEXELS * 2.0);
    vec2 knownUv = uv + vec2(0.0, 0.5);
    float land = coarse > 0.5 ? texture2DLod(s_coverCoarse, uv, 0.0).r : texture2DLod(s_coverMid, uv, 0.0).r;
    float knownAt = coarse > 0.5 ? texture2DLod(s_coverCoarse, knownUv, 0.0).r : texture2DLod(s_coverMid, knownUv, 0.0).r;
    return smoothstep(0.0, SOFT_GROUND, y - land) * clamp((u_rainCover.z - knownAt) / u_rainCover.w, 0.0, 1.0);
}

// RG11B10F keeps 6 bits of red and green and 5 of blue and drops the rest at every blend. Some twenty faint layers of haze
// would lose enough blue that way to stain the sky yellow, so up to one step is added back, dithered.
vec3 storageLift(vec2 uv, vec2 pixel, float layer)
{
    vec3 stored = max(rainScene(uv), vec3_splat(1e-4));
    float noise = fract(52.9829189 * fract(dot(pixel + 5.588238 * layer, vec2(0.06711056, 0.00583715))));
    return exp2(floor(log2(stored)) - vec3(6.0, 6.0, 5.0)) * noise * u_rainLayer.w;
}

void main()
{
    float segment = floor(v_texcoord0.x / SEGMENT_STRIDE);
    float ring = floor(v_texcoord0.y / RING_STRIDE);
    float across = v_texcoord0.x - segment * SEGMENT_STRIDE;   // variant widths
    float down = v_texcoord0.y - ring * RING_STRIDE;           // texture heights
    float variant = mod(segment + 2.0 * ring, 4.0);            // neighbours differ
    vec4 params = u_rainRings[int(ring + 0.5)];
    float coarse = params.z;

    // --- 1. Cross-fade: a segment's quad reaches both neighbours' centres, its weight falls to 0 there. ---
    vec2 dir = vec2(cos(segment * params.x), sin(segment * params.x));
    float invTan = params.y;
    vec3 d = v_world.xyz - cameraPosition.xyz;
    vec2 dh = d.xz + u_rainCover.xy * d.y;                // rain space
    float lateral = dot(dh, vec2(-dir.y, dir.x));
    float weight = clamp(1.0 - abs(lateral / max(dot(dh, dir), 1e-3)) * invTan, 0.0, 1.0);

    // --- 2. Top fade, as for the far curtains. ---
    weight *= 1.0 - smoothstep(cameraPosition.y + 15.0, cameraPosition.y + 25.0, v_world.y);

    // --- 3. Cover: the column of this pixel, softened only towards more covered neighbours, so no rain leaks
    // past the surface or roof of the pixel's own column. ---
    float cellSize = coarse > 0.5 ? COARSE_CELL : MID_CELL;
    vec2 h = (v_world.xz + u_rainCover.xy * v_world.y) / cellSize;
    vec2 cell = floor(h);
    vec2 f = h - cell;
    vec2 towards = step(vec2_splat(0.5), f) * 2.0 - 1.0;
    vec2 border = vec2_splat(1.0) - smoothstep(vec2_splat(0.0), vec2_splat(SOFT_CELL), min(f, vec2_splat(1.0) - f));
    float own = cellOpen(cell, v_world.y, coarse);
    float open = own;
    if (own > 0.0)
    {
        float nx = cellOpen(cell + vec2(towards.x, 0.0), v_world.y, coarse);
        float nz = cellOpen(cell + vec2(0.0, towards.y), v_world.y, coarse);
        open = min(mix(own, min(own, nx), border.x), mix(own, min(own, nz), border.y));
    }
    weight *= open;

    // --- 4. Soft depth: behind the quad the ring's slab holds rain only up to the surface seen. ---
    vec4 clipPos = mul(projection, mul(view, vec4(v_world.xyz, 1.0)));
    vec2 ndc     = clipPos.xy / clipPos.w;
    vec2 screenUv = rainScreenUv(ndc);
    if (screenUv.x < 0.0 || screenUv.x > 1.0 || screenUv.y < 0.0 || screenUv.y > 1.0)
        discard;
    float deviceDepth = texture2D(depthTexture, screenUv).r;
    if (deviceDepth < 0.99999)
    {
#if BGFX_SHADER_LANGUAGE_GLSL
        float ndcDepth = deviceDepth * 2.0 - 1.0;
#else
        float ndcDepth = deviceDepth;
#endif
        vec4 worldPos4 = mul(viewProjectionInv, vec4(ndc, ndcDepth, 1.0));
        vec3 surface = worldPos4.xyz / worldPos4.w;
        weight *= clamp(length(surface - v_world.xyz) / (RING_SPAN * length(d.xz)), 0.0, 1.0);
    }

    // --- 5. Streaks. The variant repeats across the segment, sampled as in fs_rain_soft.sc (no seams). ---
    vec2 unwrapped = vec2(across * 0.25, down);
    vec2 dx = dFdx(unwrapped);
    vec2 dy = dFdy(unwrapped);
    float pad = min(2.0 * max(abs(dx.x), abs(dy.x)) + 2.0 / ATLAS_TEXELS, 0.1);
    vec2 uv = vec2((variant + clamp(fract(across), pad, 1.0 - pad)) * 0.25, down);
    vec4 d1 = texture2DGrad(u_texture, uv, dx, dy);
    vec4 e2 = texture2DGrad(u_textureE2, uv, dx, dy);
    vec4 e3 = texture2DGrad(u_textureE3, uv, dx, dy);

    // Density levels, the sheets' mapping (RainCardEmitter): rho is the coverage relative to d1 alone at alpha 1;
    // e2 and e3 add the extra streaks, and above rho 4 the alpha itself grows.
    float rho = v_color0.a;
    float level1 = min(1.0, rho);
    if (rho > 4.0)
        level1 *= rho * 0.25;
    vec3 level = clamp(vec3(level1, rho - 1.0, (rho - 2.0) * 0.5), 0.0, 1.0);
    level = clamp(level * u_rainLayer.x, 0.0, 1.0);

    // Level 0 drawn first, then 1, then 2, as three alpha-blended sheets.
    float a1 = d1.a * level.x * weight;
    float a2 = e2.a * level.y * weight;
    float a3 = e3.a * level.z * weight;
    float streaks = (1.0 - (1.0 - a1) * (1.0 - a2) * (1.0 - a3)) * rainStrength(screenUv);
    if (ring < u_rainLayer.z - 0.5)
        streaks = 0.0;

    // Haze: the drops too fine to see one by one, as an even veil behind the ring's streaks.
    float haze = 1.0 - exp(-rho * u_rainLayer.y * weight);
    float alpha = 1.0 - (1.0 - streaks) * (1.0 - haze);
    if (alpha < 0.002)
        discard;

    vec3 water = rainStreak(screenUv, v_color0.rgb, 1.0);
    // It has the colour of the light in it, not of the view: an even veil would show ghosts of what it samples. The
    // level fog is mixed into the light already, at full brightness.
    vec3 veil = v_color0.rgb * mix(HAZE_LIGHT, 1.0, params.w);
    vec3 lift = storageLift(screenUv, gl_FragCoord.xy, ring + 11.0 * mod(segment, 2.0)) / alpha;
    gl_FragColor = vec4(mix(veil, water, streaks / alpha) + lift, alpha);
}
