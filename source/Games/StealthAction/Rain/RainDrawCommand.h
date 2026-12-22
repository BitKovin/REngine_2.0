// RainDrawCommand - the instanced billboard draw all rain shares: ParticleDrawCommand's, plus last frame's picture
// for the shaders that light water by what is seen through it (rain_water.sh), plus what a derived command binds.

#pragma once

#include "RainProfile.h"

#include <Particle/ParticleDrawCommand.h>

#include <glm/glm.hpp>

class Shader;

class RainDrawCommand : public ParticleDrawCommand
{
public:
    glm::vec4 Water = glm::vec4(0.0f);   // rain_water.sh u_rainWater
    // Moves the sky to infinity first (RainSky): rain far away must not end where the level's sky surfaces stand.
    bool PastSky = false;

    static glm::vec4 WaterOf(const RainProfile& p) { return glm::vec4(p.waterBright, p.waterRim, p.dayStrength, 0.0f); }

    void DrawForward(const mat4& view, const mat4& projection) override;

protected:
    virtual void Bind(Shader& shader) const {}   // more uniforms and textures, after the shared ones
};
