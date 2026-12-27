$input v_texcoord0, v_color0, v_normal, v_world, v_texcoord1, v_tangent, v_bitangent

#include <bgfx_shader.sh>

// Finds what the depth texture does not hold (characters): the depth this is tested with lies just in front of the surface
// in that texture, so the test fails only where something else stands closer. RainLayerDrawCommand marks those pixels in the
// stencil. Nothing is drawn.
SAMPLER2D(depthTexture, 0);

uniform mat4 view;              // without the camera's position: v_world is relative to the camera
uniform mat4 projection;
uniform mat4 viewProjectionInv;

#define CLEARLY_CLOSER 0.88     // share of the surface's distance; less is the slope of the surface itself within a pixel

void main()
{
    vec4 clipPos = mul(projection, mul(view, vec4(v_world.xyz, 1.0)));
    vec2 ndc = clipPos.xy / clipPos.w;
#if BGFX_SHADER_LANGUAGE_GLSL
    vec2 uv = ndc * 0.5 + 0.5;
#else
    vec2 uv = ndc * vec2(0.5, -0.5) + 0.5;
#endif
    float deviceDepth = texture2DLod(depthTexture, uv, 0.0).r;
    float testDepth = 0.99999;   // the sky, which RainSky moves behind this
    if (deviceDepth < 0.99999)
    {
#if BGFX_SHADER_LANGUAGE_GLSL
        float ndcDepth = deviceDepth * 2.0 - 1.0;
#else
        float ndcDepth = deviceDepth;
#endif
        vec4 surface = mul(viewProjectionInv, vec4(ndc, ndcDepth, 1.0));
        vec4 closer = mul(projection, mul(view, vec4(surface.xyz / surface.w * CLEARLY_CLOSER, 1.0)));
        testDepth = closer.z / closer.w;
#if BGFX_SHADER_LANGUAGE_GLSL
        testDepth = testDepth * 0.5 + 0.5;
#endif
    }
    gl_FragDepth = testDepth;
    gl_FragColor = vec4_splat(0.0);
}
