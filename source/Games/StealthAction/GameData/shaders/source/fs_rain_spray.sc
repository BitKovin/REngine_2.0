$input v_texcoord0, v_color0, v_normal, v_world, v_texcoord1, v_tangent, v_bitangent

#include <bgfx_shader.sh>

// Ground spray and far splash patches: texture x instance colour with a soft fade against the scene depth.

SAMPLER2D(u_texture, 0);
// Same depth sampling as fs_decal: the depth resolve buffer, reprojected per pixel.
SAMPLER2D(depthTexture, 1);

uniform mat4 view;
uniform mat4 projection;
uniform mat4 viewProjectionInv;

#define SOFT_DEPTH_RANGE 0.25   // m, a quad fades out as it approaches geometry instead of cutting into it

void main()
{
    vec4 texColor = texture2D(u_texture, v_texcoord0) * v_color0;

    // Far patches are mipped to very low alpha: fs_unlit's cut at 0.01 would remove them.
    if (texColor.a < 0.002)
        discard;

    vec4 clipPos = mul(projection, mul(view, vec4(v_world.xyz, 1.0)));
    vec2 ndc     = clipPos.xy / clipPos.w;

#if BGFX_SHADER_LANGUAGE_GLSL
    // OpenGL render targets are stored bottom-up, so NDC's +Y-up already matches the texture's +V.
    vec2 screenUv = ndc * vec2(0.5, 0.5) + 0.5;
#else
    // D3D/Metal/Vulkan render targets are stored top-down, so NDC's +Y-up is inverted.
    vec2 screenUv = ndc * vec2(0.5, -0.5) + 0.5;
#endif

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

    // The instance alpha may exceed 1 to lift an atlas's faint drops.
    gl_FragColor = vec4(texColor.rgb, min(texColor.a, 1.0) * depthFade);
}
