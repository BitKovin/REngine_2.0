$input v_texcoord0, v_color0, v_normal, v_world, v_texcoord1, v_tangent, v_bitangent

#include <bgfx_shader.sh>

// Near drops: streaks from rain_streaks.png, one of 8 tiles across.
SAMPLER2D(u_texture, 0);
SAMPLER2D(s_lastFrame, 1);

uniform mat4 view;
uniform mat4 projection;

#include "rain_water.sh"

#define TILES 8.0

void main()
{
    float alpha = texture2D(u_texture, v_texcoord0).a * v_color0.a;
    if (alpha < 0.004)
        discard;

    vec4 clipPos = mul(projection, mul(view, vec4(v_world.xyz, 1.0)));
    vec2 uv = rainScreenUv(clipPos.xy / clipPos.w);
    // The bright core sits a little off centre, as light comes from one side.
    float across = fract(v_texcoord0.x * TILES) * 2.0 - 1.0;
    float core = 1.0 - smoothstep(0.10, 0.55, abs(across + 0.12));
    // A streak of a few pixels cannot hold two tones without flicker: it shows their mean.
    core = mix(core, 0.7, smoothstep(0.25, 0.7, fwidth(v_texcoord0.x) * TILES * 2.0));
    vec3 seen;
    float strength;
    rainView(uv, rainSpriteGaze(v_texcoord0.x), seen, strength);
    vec3 rim = rainBehind(uv) * (1.0 - u_rainWater.y);
    gl_FragColor = vec4(mix(rim, rainWater(seen, v_color0.rgb), core), alpha * strength);
}
