// glassstandin.vert for many drawn in one go. Quick 3D (6.12) has the names of
// an instance's matrices in the shaders of such alone, so one can't do for both.
VARYING vec4 drawnAt;
VARYING vec2 uvs;

void MAIN()
{
    uvs = UV0;
    drawnAt = INSTANCE_MODELVIEWPROJECTION_MATRIX * vec4(VERTEX, 1.0);
    POSITION = drawnAt;
}
