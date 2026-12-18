// Shared LUT sampling code - copied identically into every game's shaders/source/post/.

#ifndef POST_LUT_SH
#define POST_LUT_SH

vec3 SampleLut(sampler2D lut, float lutSize, vec3 color)
{
    color = clamp(color, 0.0, 1.0);

    float N        = lutSize;   // height of the LUT = slice size N
    float maxColor = N - 1.0;

    // Blue slice index + fractional part for linear interpolation in blue
    float b    = color.b * maxColor;
    float cell = floor(b);
    float frac = b - cell;

    // Sample two adjacent blue slices
    // +0.5 is REQUIRED so hardware bilinear hits the exact LUT grid points
    float u0 = (cell * N + color.r * maxColor + 0.5) / (N * N);
    float u1 = ((cell + 1.0) * N + color.r * maxColor + 0.5) / (N * N);
    float v  = (color.g * maxColor + 0.5) / N;

    vec3 slice0 = texture2DLod(lut, vec2(u0, v), 0.0).rgb;
    vec3 slice1 = texture2DLod(lut, vec2(u1, v), 0.0).rgb;

    return mix(slice0, slice1, frac);
}

#endif
