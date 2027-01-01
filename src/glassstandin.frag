// The picture of the glass that stands here, just as it was drawn: what it
// gives off is taken as it is, and no light falls on it.
VARYING vec4 place;

// The light that Quick 3D (6.12) writes as this: it goes by roots of it that
// come near sRGB, here solved for the eighth root.
float lightOf(float seen)
{
    if (seen <= 0.002)
        return 0.0;
    float root = max(pow(seen, 0.275), 0.43);
    for (int i = 0; i < 4; ++i) {
        float two = root * root;
        root -= (0.585122381 * two * two + 0.783140355 * two - 0.368262736 * root - seen)
              / (2.340489524 * two * root + 1.56628071 * root - 0.368262736);
    }
    return pow(root, 8.0);
}

void MAIN()
{
    vec2 at = place.xy / place.w * 0.5 + 0.5;
    if (NDC_Y_UP > 0.5)
        at.y = 1.0 - at.y;
    BASE_COLOR = vec4(0.0, 0.0, 0.0, 1.0);
    METALNESS = 0.0;
    ROUGHNESS = 1.0;
    SPECULAR_AMOUNT = 0.0;
    vec3 drawn = textureLod(seen, at, 0.0).rgb;
    EMISSIVE_COLOR = vec3(lightOf(drawn.r), lightOf(drawn.g), lightOf(drawn.b));
}

// Without what it would mirror of its surroundings, which the picture has.
void POST_PROCESS()
{
    COLOR_SUM = vec4(EMISSIVE.rgb, 1.0);
}
