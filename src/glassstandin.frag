// The picture of the glass, or of what is soft, that stands here, just as it was drawn: what it
// gives off is taken as it is, and no light falls on it.
VARYING vec4 drawnAt;
VARYING vec2 uvs;

void MAIN()
{
    if (cut && texture(holes, uvs).a < 0.004)
        discard;
    vec2 at = drawnAt.xy / drawnAt.w * 0.5 + 0.5;
    if (NDC_Y_UP > 0.5)
        at.y = 1.0 - at.y;
    BASE_COLOR = vec4(0.0, 0.0, 0.0, 1.0);
    METALNESS = 0.0;
    ROUGHNESS = 1.0;
    SPECULAR_AMOUNT = 0.0;
    EMISSIVE_COLOR = textureLod(seen, at, 0.0).rgb;
}

// Without what it would mirror of its surroundings, which the picture has.
void POST_PROCESS()
{
    COLOR_SUM = vec4(EMISSIVE.rgb, 1.0);
}
