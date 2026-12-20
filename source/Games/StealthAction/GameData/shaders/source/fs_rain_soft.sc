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

#define SIDE_FADE 0.15         // fraction of the local U faded to 0 at each side. The card textures scroll in
                               // V, so the side fade cannot be baked into them; it is rebuilt here from the
                               // 4-wide atlas (v_texcoord0.x = variant/4 + localU/4).

void main()
{
    // --- 1. Side fade from the local U of the 4-variant atlas. ---
    float localU = fract(v_texcoord0.x * 4.0);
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
    vec4 texColor = texture2D(u_texture, v_texcoord0) * v_color0;

    float alpha = texColor.a * side * depthFade;

    // --- 4. Top fade: card tops melt out above camera y + 25..40 m (RAIN_DESIGN.md 6.2 "top fades by world height"). ---
    alpha *= 1.0 - smoothstep(cameraPosition.y + 25.0, cameraPosition.y + 40.0, v_world.y);

    if (alpha < 0.01)
        discard;

    gl_FragColor = vec4(texColor.rgb, alpha);
}
