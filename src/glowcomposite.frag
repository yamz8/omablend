// The glow laid over the picture: the three blurred sizes of the emission,
// weighted and scaled, before the picture is tonemapped.
void MAIN()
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
    FRAGCOLOR = vec4(lifted, alpha);
}
