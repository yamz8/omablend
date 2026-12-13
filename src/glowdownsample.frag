// The emission at a smaller size: each pixel the mean of the four it
// covers, so a thin bright edge isn't lost between samples.
void MAIN()
{
    vec2 texel = 1.0 / vec2(textureSize(emission, 0));
    vec3 sum = texture(emission, INPUT_UV + texel * vec2(-0.5, -0.5)).rgb
             + texture(emission, INPUT_UV + texel * vec2(0.5, -0.5)).rgb
             + texture(emission, INPUT_UV + texel * vec2(-0.5, 0.5)).rgb
             + texture(emission, INPUT_UV + texel * vec2(0.5, 0.5)).rgb;
    FRAGCOLOR = vec4(sum * 0.25, 1.0);
}
