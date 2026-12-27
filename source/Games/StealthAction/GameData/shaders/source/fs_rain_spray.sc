$input v_texcoord0, v_color0, v_normal, v_world, v_texcoord1, v_tangent, v_bitangent

#include <bgfx_shader.sh>

// Ground spray and far splash patches: splashing water with a soft fade against the scene depth.

SAMPLER2D(u_texture, 0);
// Same depth sampling as fs_decal: the depth resolve buffer, reprojected per pixel.
SAMPLER2D(depthTexture, 1);
SAMPLER2D(s_lastFrame, 2);

uniform mat4 view;
uniform mat4 projection;
uniform mat4 viewProjectionInv;

#include "rain_water.sh"

#define SOFT_DEPTH_RANGE 0.25   // m, a quad fades out as it approaches geometry instead of cutting into it

void main()
{
    // The instance alpha may exceed 1 to lift an atlas's faint drops.
    float alpha = min(texture2D(u_texture, v_texcoord0).a * v_color0.a * FILM_ALPHA, 1.0);

    // Far patches are mipped to very low alpha: fs_unlit's cut at 0.01 would remove them.
    if (alpha < 0.002)
        discard;

    vec4 clipPos = mul(projection, mul(view, vec4(v_world.xyz, 1.0)));
    vec2 ndc     = clipPos.xy / clipPos.w;
    vec2 screenUv = rainScreenUv(ndc);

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

    // Dense and thin parts blur together at this distance.
    vec3 seen;
    float strength;
    rainView(screenUv, rainSpriteGaze(v_texcoord0.x), seen, strength);
    gl_FragColor = vec4(rainFilm(screenUv, v_color0.rgb, 0.5, seen), alpha * depthFade * strength);
}
