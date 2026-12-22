$input v_texcoord0, v_color0, v_normal, v_world, v_texcoord1, v_tangent, v_bitangent

#include <bgfx_shader.sh>

SAMPLER2D(u_texture, 0);
// Same depth sampling as fs_decal: the depth resolve buffer, reprojected per pixel.
SAMPLER2D(depthTexture, 1);

uniform mat4 view;
uniform mat4 projection;
uniform mat4 viewProjectionInv;
// The camera position, set by Renderer::SetSurfaceShaderUniforms like in fs_default_env.sc.
uniform vec4 cameraPosition;

// ---------------------------------------------------------------------------
// Tunables
// ---------------------------------------------------------------------------

#define SOFT_DEPTH_RANGE 0.5   // m, the fade band against the scene depth: a card fades out as it approaches
                               // geometry, so it never shows a hard cut where it meets a surface.

// Variant widths of the streak texture across a sheet, per band (RainCardBand::uRepeat holds the same values):
// under 1 gives wider streaks, over 1 finer and more of them.
#define MID_REPEAT 0.6
#define FAR_REPEAT 1.9
#define ATLAS_TEXELS 1024.0

#define SIDE_FADE 0.40         // fraction of the local U faded to 0 at each side, smoothstep-shaped so a sheet
                               // has no flat plateau (Part A). The card textures scroll in V, so the side fade
                               // cannot be baked into them; it is rebuilt here from the sheet's own U.

void main()
{
    // --- 1. Unpack U (RainCardEmitter: (band * 4 + variant) * 2 + across * repeat), side fade across the sheet. ---
    float code = floor(v_texcoord0.x * 0.5);
    float variant = mod(code, 4.0);
    float repeat = code < 4.0 ? MID_REPEAT : FAR_REPEAT;
    float scrolled = v_texcoord0.x - code * 2.0;   // variant widths from the sheet's left edge
    float localU = clamp(scrolled / repeat, 0.0, 1.0);
    float side = smoothstep(0.0, SIDE_FADE, localU) * smoothstep(0.0, SIDE_FADE, 1.0 - localU);

    // --- 2. Soft depth fade against the scene depth, reprojection as in fs_decal.sc. ---
    vec4 clipPos = mul(projection, mul(view, vec4(v_world.xyz, 1.0)));
    vec2 ndc     = clipPos.xy / clipPos.w;

#if BGFX_SHADER_LANGUAGE_GLSL
    // OpenGL render targets are stored bottom-up, so NDC's +Y-up already matches the texture's +V.
    vec2 screenUv = ndc * vec2(0.5, 0.5) + 0.5;
#else
    // D3D/Metal/Vulkan render targets are stored top-down, so NDC's +Y-up is inverted.
    vec2 screenUv = ndc * vec2(0.5, -0.5) + 0.5;
#endif

    // Defensive: reject if the reprojection lands outside the screen instead of sampling a clamped edge texel.
    if (screenUv.x < 0.0 || screenUv.x > 1.0 || screenUv.y < 0.0 || screenUv.y > 1.0)
        discard;

    float deviceDepth = texture2D(depthTexture, screenUv).r;
    float depthFade = 1.0;
    if (deviceDepth < 0.99999)
    {
#if BGFX_SHADER_LANGUAGE_GLSL
        float ndcDepth = deviceDepth * 2.0 - 1.0; // GL clip space z: -1..1
#else
        float ndcDepth = deviceDepth;             // D3D/Metal/Vulkan clip space z: 0..1
#endif
        vec4 worldPos4  = mul(viewProjectionInv, vec4(ndc, ndcDepth, 1.0));
        vec3 surfacePos = worldPos4.xyz / worldPos4.w;
        depthFade = clamp(length(surfacePos - v_world.xyz) / SOFT_DEPTH_RANGE, 0.0, 1.0);
    }

    // --- 3. Texture x instance colour, with the two fades. ---
    // The variant repeats across the sheet (its U edges are seamless). The gradients are those of the unwrapped
    // coordinate, so the wrap leaves no mip seam, and the sample stays half a footprint inside the variant, so the
    // mips do not mix in its neighbour.
    vec2 unwrapped = vec2(scrolled * 0.25, v_texcoord0.y);
    vec2 dx = dFdx(unwrapped);
    vec2 dy = dFdy(unwrapped);
    float pad = min(2.0 * max(abs(dx.x), abs(dy.x)) + 2.0 / ATLAS_TEXELS, 0.1);   // in variant widths
    float within = clamp(fract(scrolled), pad, 1.0 - pad);
    vec4 texColor = texture2DGrad(u_texture, vec2((variant + within) * 0.25, v_texcoord0.y), dx, dy) * v_color0;

    float alpha = texColor.a * side * depthFade;

    // --- 4. Top fade: the far band's tops melt out above camera y + 15..25 m (Part A; RAIN_DESIGN.md 6.2
    // "top fades by world height"). Mid sheets are 3-5 m tall and rarely reach this high; the fade only ever
    // softens a top edge, never adds one. ---
    alpha *= 1.0 - smoothstep(cameraPosition.y + 15.0, cameraPosition.y + 25.0, v_world.y);

    if (alpha < 0.01)
        discard;

    gl_FragColor = vec4(texColor.rgb, alpha);
}
