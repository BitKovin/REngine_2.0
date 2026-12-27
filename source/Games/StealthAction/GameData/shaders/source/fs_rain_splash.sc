$input v_texcoord0, v_color0, v_normal, v_world, v_texcoord1, v_tangent, v_bitangent

#include <bgfx_shader.sh>

// Near splashes, splats and ripples.
SAMPLER2D(u_texture, 0);
SAMPLER2D(s_lastFrame, 1);

uniform mat4 view;
uniform mat4 projection;

#include "rain_water.sh"

void main()
{
    float texAlpha = texture2D(u_texture, v_texcoord0).a;
    float alpha = min(texAlpha * v_color0.a * FILM_ALPHA, 1.0);
    if (alpha < 0.004)
        discard;

    vec4 clipPos = mul(projection, mul(view, vec4(v_world.xyz, 1.0)));
    vec2 uv = rainScreenUv(clipPos.xy / clipPos.w);
    vec3 seen;
    float strength;
    rainView(uv, rainSpriteGaze(v_texcoord0.x), seen, strength);
    gl_FragColor = vec4(rainFilm(uv, v_color0.rgb, smoothstep(0.07, 0.38, texAlpha), seen), alpha * strength);
}
