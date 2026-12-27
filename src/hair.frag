// Hair as the drawn views light it: Kajiya and Kay's "Rendering Fur with Three
// Dimensional Textures" (1989), where a strand is lit by how square the light
// falls on it and shines in a cone about its own way, with two highlights as
// Marschner's fibres have (see pathfibres.h, which is what the traced render
// uses): a white one off its surface, and one in its own colour from within,
// a little further up. The coat as a whole is lit by the way the skin faces,
// as strands in its shade would else be as bright as those in the light.
VARYING vec3 outward;
VARYING vec3 lengthwise;
VARYING vec2 strand;
VARYING float other;

float cone(vec3 toLight, vec3 toEye, float sharp, float shift)
{
    vec3 along = normalize(normalize(lengthwise) + normalize(outward) * shift);
    float slant = dot(along, normalize(toLight + toEye));
    return pow(max(0.0, 1.0 - slant * slant), sharp);
}

float facing(vec3 toLight)
{
    return clamp((dot(normalize(outward), toLight) + 0.5) / 1.5, 0.0, 1.0);
}

vec3 matte(vec3 toLight, vec3 color)
{
    float slant = dot(normalize(lengthwise), toLight);
    // More than one strand alone sends on, as light goes on from one to the
    // next in a coat.
    return 1.5 * color * facing(toLight) * mix(1.0, sqrt(max(0.0, 1.0 - slant * slant)), 0.6);
}

// How much light reaches this far down between the strands.
float reached(float far)
{
    return mix(0.45, 1.0, smoothstep(0.0, 0.75, far));
}

void DIRECTIONAL_LIGHT()
{
    DIFFUSE += LIGHT_COLOR * SHADOW_CONTRIB * reached(strand.x) * matte(TO_LIGHT_DIR, BASE_COLOR.rgb);
}

void POINT_LIGHT()
{
    DIFFUSE += LIGHT_COLOR * LIGHT_ATTENUATION * SHADOW_CONTRIB * reached(strand.x) * matte(TO_LIGHT_DIR, BASE_COLOR.rgb);
}

void SPOT_LIGHT()
{
    DIFFUSE += LIGHT_COLOR * LIGHT_ATTENUATION * SPOT_FACTOR * SHADOW_CONTRIB * reached(strand.x) * matte(TO_LIGHT_DIR, BASE_COLOR.rgb);
}

void SPECULAR_LIGHT()
{
    float sharp = mix(120.0, 6.0, sqrt(ROUGHNESS));
    float first = cone(TO_LIGHT_DIR, VIEW_VECTOR, sharp, -0.08) * mix(0.14, 0.03, ROUGHNESS);
    float second = cone(TO_LIGHT_DIR, VIEW_VECTOR, sharp * 0.35, 0.12) * mix(0.5, 0.15, ROUGHNESS);
    SPECULAR += LIGHT_COLOR * LIGHT_ATTENUATION * SHADOW_CONTRIB * reached(strand.x) * facing(TO_LIGHT_DIR)
        * (vec3(first) + BASE_COLOR.rgb * second);
}

void MAIN()
{
    vec3 color = mix(mix(rootColor.rgb, tipColor.rgb, strand.x), mix(otherRoot.rgb, otherTip.rgb, strand.x), other);
    color *= shades.y + shades.z * strand.y;
    BASE_COLOR = vec4(min(color, vec3(1.0)), 1.0);
    METALNESS = 0.0;
    ROUGHNESS = dullness;
    SPECULAR_AMOUNT = 0.0;
    NORMAL = normalize(outward);
    OCCLUSION_AMOUNT = reached(strand.x);
}
