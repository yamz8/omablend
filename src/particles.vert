// Particles as the drawn views have them (shownparticles.h): one shape, and an
// instance for each with its place, size and turn. What an instance's data is
// for is its glow and its opacity. The scene may be drawn larger than it is
// (see shadowfit.h), eye and all, so lengths are taken from the matrices.
VARYING vec3 tint;
VARYING vec2 own; // Its glow and its opacity.
VARYING vec2 across;
// For what stands in for it behind glass (see glassstandin.vert).
VARYING vec4 drawnAt;
VARYING vec2 uvs;

void MAIN()
{
    tint = INSTANCE_COLOR.rgb;
    own = INSTANCE_DATA.xy;
    across = VERTEX.xy * 2.0;
    uvs = UV0;
    vec4 place = INSTANCE_MODEL_MATRIX * vec4(VERTEX, 1.0);
    if (kind == 1) {
        // The ends of a streak are round however long it is.
        place.xyz += normalize((INSTANCE_MODEL_MATRIX * vec4(0.0, 0.0, 1.0, 0.0)).xyz) * NORMAL.z * 0.5 * length((INSTANCE_MODEL_MATRIX * vec4(1.0, 0.0, 0.0, 0.0)).xyz);
    } else if (kind == 2) {
        // A puff is a square that faces the eye.
        vec4 middle = INSTANCE_MODEL_MATRIX * vec4(0.0, 0.0, 0.0, 1.0);
        float size = length((INSTANCE_MODEL_MATRIX * vec4(1.0, 0.0, 0.0, 0.0)).xyz);
        vec3 right = normalize(vec3(VIEW_MATRIX[0][0], VIEW_MATRIX[1][0], VIEW_MATRIX[2][0]));
        vec3 up = normalize(vec3(VIEW_MATRIX[0][1], VIEW_MATRIX[1][1], VIEW_MATRIX[2][1]));
        place = vec4(middle.xyz + (right * VERTEX.x + up * VERTEX.y) * size, 1.0);
    }
    drawnAt = VIEWPROJECTION_MATRIX * place;
    POSITION = drawnAt;
}
