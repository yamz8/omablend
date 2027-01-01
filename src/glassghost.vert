// Glass that isn't in this picture, as another has it, but still casts its
// shadow here. Quick 3D (6.12) gives whatever a camera doesn't see no shadow
// either, so it is there for the lights and out of the picture for the eye,
// which is told by where the eye itself comes: in the middle and no way off, or
// without perspective in the middle along with what is straight ahead.
VARYING vec2 uvs;

void MAIN()
{
    uvs = UV0;
    mat4 seen = MODELVIEWPROJECTION_MATRIX * inverse(MODEL_MATRIX);
    vec4 here = seen * vec4(eye, 1.0);
    vec4 on = seen * vec4(eye + ahead, 1.0);
    float slack = 1.0e-4 * (1.0 + length(eye));
    bool level = abs(here.w - 1.0) < 1.0e-5 && abs(on.w - 1.0) < 1.0e-5;
    bool own = level ? abs(here.x) + abs(here.y) + abs(on.x) + abs(on.y) < slack
                     : abs(here.x) + abs(here.y) + abs(here.w) < slack;
    POSITION = own ? vec4(2.0, 2.0, 2.0, 1.0) : MODELVIEWPROJECTION_MATRIX * vec4(VERTEX, 1.0);
}
