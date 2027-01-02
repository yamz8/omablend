// The three steps of the glow (see EmissionGlow.qml), all in one program that
// is told which to do. Quick 3D (6.12) keeps what it has made of a program for
// as long as the window lives and finds it by where the program lies in memory,
// though programs go with the view they were made for. A new one that came to
// lie where another was got the other's work: made smaller was then blurred,
// and the whole picture glowed. With one program it is the same work.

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
vec4 smaller()
{
    vec2 texel = 1.0 / vec2(textureSize(emission, 0));
    int across = times > 1.0 ? int(min(2.0 * ceil(times), 8.0)) : 2;
    vec3 sum = vec3(0.0);
    for (int y = 0; y < across; ++y)
        for (int x = 0; x < across; ++x)
            sum += given(INPUT_UV + texel * times * 2.0 * ((vec2(float(x), float(y)) + 0.5) / float(across) - 0.5));
    return vec4(sum / float(across * across), 1.0);
}

// One direction of a Gaussian blur, nine taps read as five by sampling
// between pixels.
vec4 blurred()
{
    vec2 delta = blurDirection / INPUT_SIZE;
    vec3 sum = texture(INPUT, INPUT_UV).rgb * 0.2270270270;
    sum += texture(INPUT, INPUT_UV + delta * 1.3846153846).rgb * 0.3162162162;
    sum += texture(INPUT, INPUT_UV - delta * 1.3846153846).rgb * 0.3162162162;
    sum += texture(INPUT, INPUT_UV + delta * 3.2307692308).rgb * 0.0702702703;
    sum += texture(INPUT, INPUT_UV - delta * 3.2307692308).rgb * 0.0702702703;
    return vec4(sum, 1.0);
}

// The glow laid over the picture: the three blurred sizes of the emission,
// weighted and scaled, before the picture is tonemapped.
vec4 laidOver()
{
    vec4 scene = texture(INPUT, INPUT_UV);
    vec3 glow = (texture(glowNear, INPUT_UV).rgb * nearWeight
               + texture(glowMid, INPUT_UV).rgb * midWeight
               + texture(glowFar, INPUT_UV).rgb * farWeight) * intensity;
    // A picture that glows, as a screen's, would be a haze under its own
    // halo; it keeps its detail and only the halo around it shows whole.
    if (texture(emission, INPUT_UV).a < 0.5)
        glow *= 0.15;
    // Screened on: over the dark the glow shows whole, over what is
    // already bright it only lifts it part of the way, so a halo keeps its
    // colour. Where there is no glow the picture is untouched.
    vec3 lifted = scene.rgb + glow * (1.0 - clamp(scene.rgb, 0.0, 1.0));
    // Where the picture is see-through, the glow brings its own cover, so
    // a halo shows on a transparent render too. The colour is kept
    // premultiplied, as the picture is.
    float cover = clamp(max(glow.r, max(glow.g, glow.b)), 0.0, 1.0);
    float alpha = scene.a + cover * (1.0 - scene.a);
    return vec4(lifted, alpha);
}

void MAIN()
{
    FRAGCOLOR = part < 0.5 ? smaller() : part < 1.5 ? blurred() : laidOver();
}
