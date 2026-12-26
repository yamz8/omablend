// What a point gives off. Where an object glows with an image (alpha 0, see
// emission.augment) the emission is without it, and the picture has the two
// together with what the surface reflects: so it is the picture, but never
// more than the emission. Where a picture of its own says what glows (alpha
// 0.5), most of the object may not: there it is only what is brighter than a
// surface gets by the light that falls on it.
vec3 given(vec2 at)
{
    vec4 own = texture(emission, at);
    if (own.a > 0.75)
        return own.rgb;
    vec3 seen = min(own.rgb, texture(INPUT, at).rgb);
    return own.a < 0.25 ? seen : seen * smoothstep(0.9, 1.5, max(seen.r, max(seen.g, seen.b)));
}

// The emission at a smaller size: each pixel the mean of the four it
// covers, so a thin bright edge isn't lost between samples.
void MAIN()
{
    vec2 texel = 1.0 / vec2(textureSize(emission, 0));
    vec3 sum = given(INPUT_UV + texel * vec2(-0.5, -0.5))
             + given(INPUT_UV + texel * vec2(0.5, -0.5))
             + given(INPUT_UV + texel * vec2(-0.5, 0.5))
             + given(INPUT_UV + texel * vec2(0.5, 0.5));
    FRAGCOLOR = vec4(sum * 0.25, 1.0);
}
