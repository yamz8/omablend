// A puff of smoke: as thick at each place as the traced render has it, where
// it thins out by the square of how far from the middle a place is, so that
// what lies along a ray through it is known. Light goes on every way from
// smoke, and round to its far side after some turns, so it is lit softly.
VARYING vec3 tint;
VARYING vec2 own;
VARYING vec2 across;

vec3 bulge()
{
    vec3 out_ = vec3(across, sqrt(max(0.0, 1.0 - dot(across, across))));
    return normalize((transpose(VIEW_MATRIX) * vec4(out_, 0.0)).xyz);
}

void DIRECTIONAL_LIGHT()
{
    DIFFUSE += LIGHT_COLOR * SHADOW_CONTRIB * BASE_COLOR.rgb * (0.35 + 0.25 * dot(bulge(), TO_LIGHT_DIR));
}

void POINT_LIGHT()
{
    DIFFUSE += LIGHT_COLOR * LIGHT_ATTENUATION * SHADOW_CONTRIB * BASE_COLOR.rgb * (0.35 + 0.25 * dot(bulge(), TO_LIGHT_DIR));
}

void SPOT_LIGHT()
{
    DIFFUSE += LIGHT_COLOR * LIGHT_ATTENUATION * SPOT_FACTOR * SHADOW_CONTRIB * BASE_COLOR.rgb * (0.35 + 0.25 * dot(bulge(), TO_LIGHT_DIR));
}

void SPECULAR_LIGHT()
{
}

void MAIN()
{
    float inside = 1.0 - dot(across, across);
    if (inside <= 0.0)
        discard;
    float thick = 1.0 - pow(max(1e-4, 1.0 - own.y), inside * sqrt(inside));
    BASE_COLOR = vec4(tint * thick, thick);
    ROUGHNESS = 1.0;
    SPECULAR_AMOUNT = 0.0;
    EMISSIVE_COLOR = tint * (own.x * shining * thick);
}
