$input v_texcoord0, v_color0, v_normal, v_world, v_texcoord1, v_tangent, v_bitangent

#include <bgfx_shader.sh>

// A soft patch of a character's shadow (Particle/SoftShadowSystem.h). Drawn by the instanced billboard, multiplies what is there.
// v_color0: rgb what a patch of weight 1 multiplies with, a the weight in the middle.

SAMPLER2D(depthTexture, 1);

uniform mat4 view;
uniform mat4 projection;
uniform mat4 viewProjectionInv;

uniform vec4 cameraPosition;
uniform vec4 fog_start;
uniform vec4 fog_end;
uniform vec4 fog_opacity;

// How far the ground may be from the flat patch: past that it hangs over an edge.
#define GROUND_NEAR 0.06
#define GROUND_FAR  0.16

void main()
{
    // Dark in the middle and gone at the rim, without an edge anywhere.
    vec2 offset = v_texcoord0 * 2.0 - 1.0;
    float inside = max(1.0 - dot(offset, offset), 0.0);
    float weight = v_color0.a * inside * inside;

    vec3 patchNormal = normalize(cross(dFdx(v_world.xyz), dFdy(v_world.xyz)));

    // What is behind the patch on the screen.
    vec4 clipPos = mul(projection, mul(view, vec4(v_world.xyz, 1.0)));
    vec2 ndc = clipPos.xy / clipPos.w;
#if BGFX_SHADER_LANGUAGE_GLSL
    vec2 screenUv = ndc * 0.5 + 0.5;
#else
    vec2 screenUv = ndc * vec2(0.5, -0.5) + 0.5;
#endif
    float deviceDepth = texture2DLod(depthTexture, screenUv, 0.0).r;
#if BGFX_SHADER_LANGUAGE_GLSL
    float ndcDepth = deviceDepth * 2.0 - 1.0;
#else
    float ndcDepth = deviceDepth;
#endif
    vec4 ground = mul(viewProjectionInv, vec4(ndc, ndcDepth, 1.0));
    float gap = abs(dot(ground.xyz / ground.w - v_world.xyz, patchNormal));
    weight *= 1.0 - smoothstep(GROUND_NEAR, GROUND_FAR, gap);

    // Fog covers the patch as it covers the ground.
    float fogFactor = (distance(v_world.xyz, cameraPosition.xyz) - fog_start.x) / max(fog_end.x - fog_start.x, 0.0001);
    weight *= 1.0 - clamp(fogFactor, 0.0, 1.0) * fog_opacity.x;

    if (weight < 0.001)
        discard;

    // Weights are exponents: patches over each other add up to one of their summed weight.
    gl_FragColor = vec4(exp(log(max(v_color0.rgb, vec3_splat(0.02))) * weight), 1.0);
}
