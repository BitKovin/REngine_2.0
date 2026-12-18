$input v_texcoord0

#include <bgfx_shader.sh>

SAMPLER2D(screenTexture, 0);
SAMPLER2D(depthTexture, 1);
SAMPLER2D(noiseTexture,  2);// @texture GameData/textures/noise/grainy5_256.jpg
SAMPLER2D(LutTexture,    3);// @texture GameData/textures/pp/main.png

uniform vec4 screenResolution;    // .xy
// textureSize() is unavailable in bgfx's cross-platform dialect;
// pass sizes from the application instead.
uniform vec4 noiseTexture_size;    // .xy = width, height
uniform vec4 LutTexture_size;      // .x  = height (N)  — width = N*N

uniform vec4 fxaaEnabled;

#include "post/fxaa.sh"
#include "post/dither.sh"
#include "post/lut.sh"

// ---------------------------------------------------------------------------
// Noise / posterize
// ---------------------------------------------------------------------------
float smoothNoise(vec2 uv)
{
    return texture2D(noiseTexture, uv).r;
}

float getAspectRatio()
{
    return noiseTexture_size.x / noiseTexture_size.y;
}

vec3 smoothPosterize(vec3 color, float steps, float softness, vec2 uv)
{
    float gammaDist = 0.6;
    color = pow(color, vec3_splat(gammaDist));

    float n = (smoothNoise(uv * 2.1) - 0.5) / steps * 0.7;
    float N = max(steps - 1.0, 1.0);

    // --- METHOD A: VALUE POSTERIZATION (Perfect Separation) ---
    float val = max(color.r, max(color.g, color.b));
    float safeVal = max(val, 0.0001);
    
    float noisyVal = clamp(val + n, 0.0, 1.0) * N;
    float valFloored = floor(noisyVal);
    float valFr = smoothstep(1.0 - softness, 1.0, fract(noisyVal));
    float postVal = min(valFloored + valFr, N) / N;
    
    vec3 valueStepped = color * (postVal / safeVal);

    // --- METHOD B: INDIVIDUAL RGB POSTERIZATION (Stylized Color Shifts) ---
    vec3 noisyRGB = clamp(color + vec3_splat(n), 0.0, 1.0) * N;
    vec3 rgbFloored = floor(noisyRGB);
    vec3 rgbFr = smoothstep(1.0 - softness, 1.0, fract(noisyRGB));
    vec3 rgbStepped = min(rgbFloored + rgbFr, vec3_splat(N)) / N;

    // --- THE MAGIC BLEND ---
    // 0.0 = Perfect preservation (no color shifting at all)
    // 1.0 = Pure RGB snapping (colors will merge again)
    // 0.2 to 0.4 = The Sweet Spot! (Beautiful hue shifts, no merging)
    float colorShiftStrength = 0.35; 
    
    vec3 finalColor = mix(valueStepped, rgbStepped, colorShiftStrength);

    return pow(finalColor, vec3_splat(1.0 / gammaDist));
}

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------
void main()
{

    vec2 coord = v_texcoord0;

    #if BGFX_SHADER_LANGUAGE_GLSL
    #else
        coord.y = 1.0 - coord.y;
    #endif

    int x = int(mod(gl_FragCoord.x, 4.0));
    int y = int(mod(gl_FragCoord.y, 4.0));
    float bayer_value = bayer4x4(y * 4 + x);

    float aspectRatio = getAspectRatio();

    vec2 res = screenResolution.xy;

    vec3 color = vec3(0.0,0.0,0.0);


    if(fxaaEnabled.x > 0.5)
    {
        color = applyFxaa(screenTexture, gl_FragCoord.xy, res).rgb;
    }else
    {
        color = texture2D(screenTexture, coord).rgb;
    }
    float depthValue = texture2D(depthTexture, coord).r;

    color = SampleLut(LutTexture, LutTexture_size.y, color);

    if(depthValue<0.25)
    {
        color = smoothPosterize(color, 60.0, 0.35, coord * vec2(aspectRatio, 1.0));
    }
    else if(depthValue<0.999)
    {
        color = smoothPosterize(color, 50.0, 0.35, coord * vec2(aspectRatio, 1.0));
    }

    color += bayer_value / 256.0;

    gl_FragColor = vec4(color, 1.0);
}
