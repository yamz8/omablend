// The light of the frame made into the picture, as pictureview.h has it: the
// exposure and the white balance, then the filmic curve. What comes out is
// still linear, as Quick 3D writes it as sRGB after this.
vec3 eased(vec3 light)
{
    const float knee = 0.4;
    const float white = 16.0;
    float most = max(light.r, max(light.g, light.b));
    if (most <= knee)
        return light;
    float past = (min(most, white) - knee) / (1.0 - knee);
    float whole = (white - knee) / (1.0 - knee);
    float peak = knee + (1.0 - knee) * past * (1.0 + past / (whole * whole)) / (1.0 + past);
    float pale = 1.0 - 1.0 / (0.15 * (most - peak) + 1.0);
    return mix(light * (peak / most), vec3(peak), pale);
}

// The colour a hair up or down, by less than half of one of the picture's 256
// levels, so that a soft gradient has no steps in it and a flat colour stays
// what it is.
vec3 dithered(vec3 seen, vec2 at)
{
    vec3 shown = mix(seen * 12.92, 1.055 * pow(max(seen, vec3(0.0031308)), vec3(1.0 / 2.4)) - 0.055, step(0.0031308, seen));
    vec3 speck = fract(sin(vec3(dot(at, vec2(12.9898, 78.233)), dot(at, vec2(39.346, 11.135)), dot(at, vec2(73.156, 52.235)))) * 43758.5453);
    shown = clamp(shown + (speck - 0.5) * 0.98 / 255.0, 0.0, 1.0);
    return mix(shown / 12.92, pow((shown + 0.055) / 1.055, vec3(2.4)), step(0.04045, shown));
}

void MAIN()
{
    vec4 frame = texture(INPUT, INPUT_UV);
    // What covers part of a pixel was multiplied by how much.
    vec3 light = frame.a > 0.0 ? frame.rgb / frame.a : vec3(0.0);
    vec3 seen = max(vec3(dot(balanceRed, light), dot(balanceGreen, light), dot(balanceBlue, light)), vec3(0.0));
    if (filmic > 0.5)
        seen = eased(seen);
    seen = dithered(min(seen, vec3(1.0)), floor(INPUT_UV * INPUT_SIZE));
    // The background is a colour that was chosen, not light, so it is laid
    // under the picture as it is.
    if (backing.a > 0.5)
        FRAGCOLOR = vec4(mix(backing.rgb, seen, frame.a), 1.0);
    else
        FRAGCOLOR = vec4(seen * frame.a, frame.a);
}
