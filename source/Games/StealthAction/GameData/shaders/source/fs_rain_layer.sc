$input v_texcoord0, v_color0, v_normal, v_world, v_texcoord1, v_tangent, v_bitangent

#include <bgfx_shader.sh>

// All rings of the distant rain at once, over the whole screen.
SAMPLER2D(u_texture, 0);        // rain_dist: density levels 0, 1 and 2 in r, g and b
SAMPLER2D(depthTexture, 1);
SAMPLER2D(s_rainCover, 2);      // RainCoverImage: mid cascade left, coarse one right; above, per cell the landing height and
                                // the cover time it became known, below, the heights over which it and its neighbours
                                // are all open and under which they are all closed
SAMPLER2D(s_rainLight, 3);      // a row per ring, once around: the light on it, a = how dense the rain is there
SAMPLER2D(s_rainNoise, 4);      // random values; g = r of the next level up (veilShafts)
SAMPLER2D(s_lastFrame, 5);

#define ALL_RINGS 1
#include "rain_layers.sh"
