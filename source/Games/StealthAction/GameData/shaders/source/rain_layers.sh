// The distant rain (RainLayerEmitter): rings around the camera, each standing for the rain up to the next one. Two shaders
// share this file. fs_rain_layer (ALL_RINGS 1) fills the screen in one draw: every view ray is walked from ring to ring
// until it meets the surface seen, and what the rings add up to is blended once. fs_rain_layer_ring (0) draws one ring
// on its own, for what the depth texture does not hold (characters), where the depth test has to cut the rain.
// The samplers are declared in the two shaders: the engine looks for their slots there and not in included files.

uniform mat4 view;              // without the camera's position: v_world is relative to the camera
uniform mat4 projection;
uniform mat4 viewProjectionInv;
uniform vec4 cameraPosition;
uniform vec4 u_rainCover;       // xy = cover slope, z = cover time, w = cell fade (s)
uniform vec4 u_rainLayer;       // x = layerAlpha times the sheets' mean fill, y = 1 / mean alpha of level 0,
                                // z = share of the streak columns that hold a streak,
                                // w = 1: the scene is stored as RG11B10F
uniform vec4 u_rainVeil;        // xz = how far the haze's shafts have drifted, y = and fallen (m, repeating every
                                // VEIL_REPEAT cells), w = how much denser they are than the gaps, 0..1
uniform vec4 u_rainPass;        // x = rings, y = texture heights fallen, the same on all rings
uniform vec4 u_rainRings[32];   // two per ring: x = radius (0 = none), y = angle between segments, z and w = 1 / m that one
                                // texture variant covers across and one texture in height;
                                // x = optical depth of its streaks, 0 = haze only, y = of its haze,
                                // z = 1: coarse cascade, w = brightness of the haze, x the light in it

#include "rain_water.sh"

#define MAX_RINGS 16            // RainLayerDrawCommand::kMaxRings
#define TWO_PI 6.2831853
#define HAZE_ABOVE 0.3          // share of the haze left high above the horizon, where it would only dull the sky
#define HAZE_GUSTS 0.4          // how much of the gusts it follows: with all of them it would come and go
#define RING_SPAN 0.4           // a ring stands for the rain this share of its distance behind it (kRingRatio - 1)
#define ATLAS_TEXELS vec2(1024.0, 512.0)
#define COLUMNS 16.0            // streak columns across a texture variant
#define CASCADE_TEXELS 64.0
#define MID_CELL 2.0            // RainCover::MID_CELL, COARSE_CELL
#define COARSE_CELL 8.0
#define SOFT_GROUND 0.4         // m, rain fades in over this height above the surface (RainCoverImage kSoftGround)
#define SLOWEST 0.5             // fall speeds of the streaks, x the median drop's
#define FASTEST 1.7
#define SOFT_CELL 0.25          // share of a cell over which it fades towards a more covered neighbour
#define VEIL_WIDTH 5.0          // m, half the distance between two shafts of haze (RainLayerEmitter kVeilWidth)
#define VEIL_HEIGHT 20.0        // m, and between their denser parts (kVeilHeight)
#define VEIL_REPEAT 256.0       // cells (kVeilRepeat), the texels of s_rainNoise
#define TOP_FROM 15.0           // m above the camera, the rain fades out
#define TOP_TO 25.0
#define DEEPEST 50.0            // m below the camera, it ends

vec2 coverUv(vec2 cell, float coarse)
{
    return (mod(cell, CASCADE_TEXELS) + 0.5 + vec2(coarse * CASCADE_TEXELS, 0.0)) / (2.0 * CASCADE_TEXELS);
}

// How open one cell is at height y: 0 below its surface, unknown or under a ceiling, and fading in after the cell
// became known.
float cellOpen(vec2 cell, float y, float coarse)
{
    vec2 land = texture2DLod(s_rainCover, coverUv(cell, coarse), 0.0).rg;
    return smoothstep(0.0, SOFT_GROUND, y - land.x) * clamp((u_rainCover.z - land.y) / u_rainCover.w, 0.0, 1.0);
}

// x = the streaks' share at rain space position h (in cells) and height y, y = the haze's.
vec2 openAir(vec2 h, float y, float coarse)
{
    vec2 cell = floor(h);
    vec2 bounds = texture2DLod(s_rainCover, coverUv(cell, coarse) + vec2(0.0, 0.5), 0.0).rg;
    if (y >= bounds.x)
        return vec2(1.0, 1.0);
    if (y <= bounds.y)
        return vec2(0.0, 0.0);

    vec2 f = h - cell;
    vec2 towards = step(vec2_splat(0.5), f) * 2.0 - 1.0;
    float own = cellOpen(cell, y, coarse);
    float nx = cellOpen(cell + vec2(towards.x, 0.0), y, coarse);
    float nz = cellOpen(cell + vec2(0.0, towards.y), y, coarse);
    float nxz = cellOpen(cell + towards, y, coarse);
    // The column of this pixel, softened only towards more covered neighbours, so no rain leaks past the surface or
    // roof of the pixel's own column.
    vec2 border = vec2_splat(1.0) - smoothstep(vec2_splat(0.0), vec2_splat(SOFT_CELL), min(f, vec2_splat(1.0) - f));
    float open = min(mix(own, min(own, nx), border.x), mix(own, min(own, nz), border.y));
    // Haze has no such edge: cut at the cells it would leave clear blocks beside every wall. It thins out from one
    // cell's middle to the next one's.
    vec2 off = abs(f - vec2_splat(0.5));
    return vec2(open, mix(mix(own, nx, off.x), mix(nz, nxz, off.x), off.y));
}

vec3 columnHash(vec3 p)
{
    p = fract(p * vec3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return fract((p.xxy + p.yxx) * p.zyx);
}

// How dense the haze is here, about 1 on average: rain comes in shafts that drift with the wind and lean with the
// rain. column = rain space position (m), the same all the way down one drop's path.
float veilShafts(vec2 column, float y, float wide)
{
    vec3 p = vec3(column.x - u_rainVeil.x, y + u_rainVeil.y, column.y - u_rainVeil.z)
             / vec3(VEIL_WIDTH * wide, VEIL_HEIGHT, VEIL_WIDTH * wide);
    vec3 i = floor(p);
    vec3 f = p - i;
    f = f * f * (vec3_splat(3.0) - 2.0 * f);
    // Each level reads the texture at a spot of its own, shifted by what its g channel is shifted by.
    vec2 at = mod(i.xz + vec2(37.0, 239.0) * i.y, VEIL_REPEAT) + f.xz + 0.5;
    vec2 levels = texture2DLod(s_rainNoise, at / VEIL_REPEAT, 0.0).rg;
    float shaft = smoothstep(0.2, 0.8, mix(levels.x, levels.y, f.y));
    return mix(1.0, 2.6 * shaft * shaft, u_rainVeil.w);
}

// RG11B10F keeps 6 bits of red and green and 5 of blue and drops the rest. Faint haze would lose enough blue that way
// to stain the sky yellow, so up to one step is added back, dithered.
vec3 storageLift(vec2 uv, vec2 pixel)
{
    vec3 stored = max(rainScene(uv), vec3_splat(1e-4));
    float noise = fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
    return exp2(floor(log2(stored)) - vec3(6.0, 6.0, 5.0)) * noise * u_rainLayer.w;
}

void main()
{
    // --- 1. The view ray: per metre of ring radius it goes n sideways (rain space), rise up and reach in all. ---
    vec3 d = v_world.xyz;
    vec2 dh = d.xz + u_rainCover.xy * d.y;
    float flatLength = max(length(dh), 1e-5);
    vec2 n = dh / flatLength;
    float rise = d.y / flatLength;
    float reach = length(d) / flatLength;
    float angle = atan2(n.y, n.x);
    // What a pixel covers: rad around the camera and m of height, per metre of radius.
    float pixelAngle = max(length(dFdx(n)), length(dFdy(n)));
    float pixelRise = max(abs(dFdx(rise)), abs(dFdy(rise)));

    vec4 clipPos = mul(projection, mul(view, vec4(d, 1.0)));
    vec2 ndc = clipPos.xy / clipPos.w;
    vec2 screenUv = rainScreenUv(ndc);
    float deviceDepth = texture2DLod(depthTexture, screenUv, 0.0).r;
    float surface = 1e9;
    if (deviceDepth < 0.99999)
    {
#if BGFX_SHADER_LANGUAGE_GLSL
        float ndcDepth = deviceDepth * 2.0 - 1.0;
#else
        float ndcDepth = deviceDepth;
#endif
        vec4 seen = mul(viewProjectionInv, vec4(ndc, ndcDepth, 1.0));
        surface = length(seen.xyz / seen.w);
    }
#if ALL_RINGS
    int firstRing = 0;
    int lastRing = MAX_RINGS - 1;
#else
    int firstRing = int(v_texcoord0.x + 0.5);
    int lastRing = firstRing;
#endif

    vec2 camera = cameraPosition.xz + u_rainCover.xy * cameraPosition.y;
    float hazeShare = mix(1.0, HAZE_ABOVE, smoothstep(0.05, 0.6, d.y / max(length(d.xz), 1e-5)));

    // --- 2. From the closest ring outwards. How strongly streaks show follows from what they show, which is known
    // only once the clearest one is, so they are summed apart from the haze they cover. ---
    float hazeLeft = 1.0;                       // light that passes the haze so far,
    float streaksLeft = 1.0;                    // and the streaks at full strength
    vec3 haze = vec3_splat(0.0);
    vec3 hazeBehind = vec3_splat(0.0);          // the part of it that streaks cover
    vec3 streakLight = vec3_splat(0.0);
    float streaks = 0.0;
    float clearest = 0.0;
    vec3 clearestSeed = vec3_splat(0.0);

    for (int ring = firstRing; ring <= lastRing; ++ring)
    {
        if (float(ring) >= u_rainPass.x)
            break;
        vec4 shape = u_rainRings[ring * 2];
        vec4 fill = u_rainRings[ring * 2 + 1];
        float radius = shape.x;
        if (radius <= 0.0)
            continue;
        float up = rise * radius;
        float away = reach * radius;
        if (away >= surface || up >= TOP_TO || up <= -DEEPEST)
            break;

        // The ring's slab holds rain only up to the surface seen.
        float weight = clamp((surface - away) / (RING_SPAN * radius), 0.0, 1.0) * (1.0 - smoothstep(TOP_FROM, TOP_TO, up));
        float y = cameraPosition.y + up;
        vec2 column = camera + n * radius;
        vec2 open = openAir(column / mix(MID_CELL, COARSE_CELL, fill.z), y, fill.z);
        if (open.y <= 0.0)
            continue;
        vec4 light = texture2DLod(s_rainLight, vec2(angle / TWO_PI, (float(ring) + 0.5) / float(MAX_RINGS)), 0.0);

        // --- Streaks: the ring's two segments that overlap here, cross-faded. Their U is the world coordinate along
        // the segment, V the world height, so moving and jumping never drag them. ---
        if (fill.x > 0.0 && open.x > 0.0)
        {
            // Coverage relative to level 0 alone at alpha 1; levels 1 and 2 add streaks, above 4 the alpha itself grows.
            float rho = (1.0 - exp(-fill.x * light.a)) * u_rainLayer.y;
            vec3 level = vec3(min(1.0, rho) * max(1.0, rho * 0.25), rho - 1.0, (rho - 2.0) * 0.5);
            level = clamp(clamp(level, 0.0, 1.0) * u_rainLayer.x, 0.0, 1.0) * weight * open.x;

            vec2 pixel = vec2(pixelAngle, pixelRise) * radius * shape.zw;   // in variant widths and texture heights
            float soft = clamp(0.75 * pixel.x * COLUMNS, 0.12, 0.5);
            float pad = min(0.5 * pixel.x + 2.0 / ATLAS_TEXELS.x, 0.1);
            float widthTexels = pixel.x * 0.25 * ATLAS_TEXELS.x;
            float heightTexels = 0.5 * pixel.y * ATLAS_TEXELS.y;
            float first = floor(angle / shape.y);
            float wrap = floor(TWO_PI / shape.y + 0.5);
            float widest = shape.y + shape.y * shape.y * shape.y / 3.0;     // tan of the angle between segments

            for (int side = 0; side < 2; ++side)
            {
                float segment = first + float(side);
                float off = angle - segment * shape.y;
                float lateral = off + off * off * off / 3.0;                // tan
                float share = 1.0 - abs(lateral) / widest;
                if (share <= 0.0)
                    continue;

                // Rain is no curtain that comes down in one piece, so the texture is cut into columns about as narrow as
                // one drop's path, and each falls at a speed of its own. A fast column is stretched as much, as fast
                // drops leave longer streaks.
                vec2 tangent = vec2(-sin(segment * shape.y), cos(segment * shape.y));
                vec3 seed = vec3(0.0, mod(segment, wrap), float(ring));
                float u = fract((dot(camera, tangent) + lateral * radius) * shape.z + columnHash(seed + vec3(50.0, 0.0, 0.0)).x);
                float path = floor(u * COLUMNS);
                float e = u * COLUMNS - path;
                seed.x = path;
                vec3 rnd = columnHash(seed);
                // Less dense rain leaves columns empty; each fades over a share of the ranks, so a change never pops.
                float filled = clamp((u_rainLayer.z * 1.05 - fract(rnd.y * 97.0)) / 0.05, 0.0, 1.0);
                if (filled <= 0.0)
                    continue;

                // Streaks fade out at the column's edges instead of being cut; the others make up for them.
                float edge = smoothstep(0.0, soft, e) * smoothstep(0.0, soft, 1.0 - e) / (1.0 - soft);
                float stretch = 1.0 / mix(SLOWEST, FASTEST, rnd.x);
                vec2 uv = vec2((floor(rnd.y * 4.0) + clamp(u, pad, 1.0 - pad)) * 0.25,
                               (u_rainPass.y - y * shape.w) + rnd.z - y * shape.w * (stretch - 1.0));
                float lod = log2(max(max(widthTexels, heightTexels * stretch), 1.0));
                vec3 alphas = min(texture2DLod(u_texture, uv, lod).rgb * edge, vec3_splat(1.0)) * filled * share * level;
                float alpha = 1.0 - (1.0 - alphas.x) * (1.0 - alphas.y) * (1.0 - alphas.z);

                float shown = alpha * hazeLeft * streaksLeft;
                streaks += shown;
                streakLight += light.rgb * (shown * 0.5 / (1.0 + rainLum(light.rgb)));
                streaksLeft *= 1.0 - alpha;
                if (shown > clearest)
                {
                    clearest = shown;
                    clearestSeed = seed;
                }
            }
        }

        // --- Haze: the drops too fine to see one by one, as drifting shafts behind the ring's streaks. ---
        float depth = fill.y * mix(1.0, light.a, HAZE_GUSTS) * hazeShare * weight * open.y;
        if (depth > 0.0)
        {
            float alpha = 1.0 - exp(-depth * veilShafts(column, y, 1.0 + fill.z));
            // It has the colour of the light in it, not of the view: an even veil would show ghosts of what it samples.
            vec3 shown = light.rgb * (fill.w * alpha * hazeLeft);
            haze += shown;
            hazeBehind += shown * (1.0 - streaksLeft);
            hazeLeft *= 1.0 - alpha;
        }
    }

    // --- 3. Each column of streaks sees the view around it in its own way; where several cross, the clearest one counts. ---
    vec3 color = haze;
    float left = hazeLeft;
    if (clearest > 0.001)
    {
        vec3 water;
        float strength;
        rainView(screenUv, columnHash(clearestSeed + vec3(100.0, 0.0, 0.0)).xy, water, strength);
        color += strength * (water * (u_rainWater.x * streaks) + streakLight - hazeBehind);
        left *= 1.0 - strength * (1.0 - streaksLeft);
    }
    float alpha = 1.0 - left;
    if (alpha < 0.002)
        discard;
    gl_FragColor = vec4((color + storageLift(screenUv, gl_FragCoord.xy)) / alpha, alpha);
}
