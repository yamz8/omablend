// A very large mesh's edges and vertices, as editfaces.vert draws them, coming
// in little by little as they are seen from nearer: not at all where they are
// "from" pixels apart, and fully at twice that. Worked out at each vertex, so
// no border shows between one block of the mesh and the next.
VARYING float strength;
void MAIN()
{
    vec3 here = (toScene * vec4(VERTEX, 1.0)).xyz;
    float apart = spacing / max(1e-9, perPixel * length(CAMERA_POSITION - here));
    strength = max(always, clamp(apart / from - 1.0, 0.0, 1.0));
    here += (CAMERA_POSITION - here) * lift;
    POINT_SIZE = pointSize;
    POSITION = VIEWPROJECTION_MATRIX * vec4(here, 1.0);
}
