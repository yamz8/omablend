// Edit mode's chosen faces, and a very large mesh's edges and vertices drawn
// as plain lines and points: a little nearer the eye than the surface they lie
// on, so it doesn't hide them.
void MAIN()
{
    vec3 here = (toScene * vec4(VERTEX, 1.0)).xyz;
    here += (CAMERA_POSITION - here) * lift;
    POINT_SIZE = pointSize;
    POSITION = VIEWPROJECTION_MATRIX * vec4(here, 1.0);
}
