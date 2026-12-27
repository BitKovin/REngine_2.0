// RainSky - lets rain be seen beyond the level's sky surfaces. The sky is a picture on faces around the level, often
// only a few dozen metres away, and those faces are in the depth buffer: distant rain would end at them in a hard edge.

#pragma once

#include <MathHelper.hpp>

class RainSky
{
public:
    // Sets the depth of every visible sky pixel to the far plane. Things in front of the sky keep theirs. For the
    // transparent pass, after everything opaque. area = x, y, width and height (px) of the part of the picture that needs it.
    static void MoveToInfinity(const mat4& view, const mat4& projection, const glm::ivec4* area = nullptr);
};
