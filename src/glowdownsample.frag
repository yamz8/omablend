// What a point gives off. Where an object glows with an image (alpha 0, see
// emission.augment) the emission is without it, and the picture has the two
// together with what the surface reflects: so it is the picture, but never
// more than the emission. Where a picture of its own says what glows (alpha
// 0.5), most of the object may not: there it is only what is brighter than a
// surface gets by the light that falls on it. Where something in the scene has
// holes, it may hide a glow that the emission has whole: no more of that comes
// through than the picture shows.
vec3 given(vec2 at)
{
    vec4 own = texture(emission, at);
    if (own.a > 0.75 && holes < 0.5)
        return own.rgb;
    vec3 seen = min(own.rgb, texture(INPUT, at).rgb);
    if (own.a > 0.75)
        return seen;
    return own.a < 0.25 ? seen : seen * smoothstep(0.9, 1.5, max(seen.r, max(seen.g, seen.b)));
}

// The emission at a smaller size: each pixel the mean of the four it
// covers, so a thin bright edge isn't lost between samples. Of a part drawn
// more finely it covers more, and of those as many as eight across are read.
void MAIN()
{
    vec2 texel = 1.0 / vec2(textureSize(emission, 0));
    int across = times > 1.0 ? int(min(2.0 * ceil(times), 8.0)) : 2;
    vec3 sum = vec3(0.0);
    for (int y = 0; y < across; ++y)
        for (int x = 0; x < across; ++x)
            sum += given(INPUT_UV + texel * times * 2.0 * ((vec2(float(x), float(y)) + 0.5) / float(across) - 0.5));
    FRAGCOLOR = vec4(sum / float(across * across), 1.0);
}
