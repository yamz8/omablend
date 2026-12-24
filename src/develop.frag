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

void MAIN()
{
    vec4 frame = texture(INPUT, INPUT_UV);
    // What covers part of a pixel was multiplied by how much.
    vec3 light = frame.a > 0.0 ? frame.rgb / frame.a : vec3(0.0);
    vec3 seen = max(vec3(dot(balanceRed, light), dot(balanceGreen, light), dot(balanceBlue, light)), vec3(0.0));
    if (filmic > 0.5)
        seen = eased(seen);
    seen = min(seen, vec3(1.0));
    // The background is a colour that was chosen, not light, so it is laid
    // under the picture as it is.
    if (backing.a > 0.5)
        FRAGCOLOR = vec4(mix(backing.rgb, seen, frame.a), 1.0);
    else
        FRAGCOLOR = vec4(seen * frame.a, frame.a);
}
