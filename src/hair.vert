// A strand of hair as a ribbon that faces the eye (hairgeometry.h gives both
// its edges the same place). The width is put on in the eye's own space, so it
// is right for a camera without perspective and for a light's shadow too.
VARYING vec3 outward;
VARYING vec3 lengthwise;
VARYING vec2 strand; // How far along, and the strand's own shade.
VARYING float other; // 1 for a strand of the other colour, as HairColors::isOther() has it.

void MAIN()
{
    mat4 toEye = VIEW_MATRIX * MODEL_MATRIX;
    vec4 place = toEye * vec4(VERTEX, 1.0);
    vec3 along = (toEye * vec4(TANGENT, 0.0)).xyz;
    bool level = PROJECTION_MATRIX[3][3] > 0.5;
    vec3 across = cross(along, level ? vec3(0.0, 0.0, 1.0) : -place.xyz);
    float size = length(across);
    across = size > 1e-9 ? across / size : vec3(1.0, 0.0, 0.0);
    // At least about half a pixel wide, or it would come and go as it moves.
    float pixel = (level ? 1.0 : max(-place.z, 0.0)) * 2.0 / max(abs(PROJECTION_MATRIX[1][1]) * viewPixels, 1e-9);
    float own = abs(UV0.x) * length(MODEL_MATRIX[0].xyz);
    float wide = max(own, 0.3 * pixel);
    // Of those made wider so many are left out that all cover as much as they
    // should, or a thin fringe would hide the face from afar.
    if (UV1.y * wide > own)
        wide = 0.0;
    place.xyz += across * (UV0.x < 0.0 ? -wide : wide);
    outward = NORMAL_MATRIX * NORMAL;
    lengthwise = (MODEL_MATRIX * vec4(TANGENT, 0.0)).xyz;
    strand = vec2(UV0.y, UV1.x);
    other = fract(UV1.x * 3571.0) < shades.x ? 1.0 : 0.0;
    POSITION = PROJECTION_MATRIX * place;
}
