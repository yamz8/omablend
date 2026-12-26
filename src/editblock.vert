// A very large mesh's edges and vertices, as editfaces.vert draws them, coming
// in little by little as they are seen from nearer: not at all where they are
// "from" pixels apart, and fully at twice that. Worked out at each vertex, so
// no border shows between one block of the mesh and the next.
VARYING float strength;
void MAIN()
{
    vec3 here = (toScene * vec4(VERTEX, 1.0)).xyz;
    vec3 toEye = CAMERA_POSITION - here;
    // Without perspective, as if from as far as the view is high.
    if (PROJECTION_MATRIX[3][3] > 0.5)
        toEye = normalize(vec3(VIEW_MATRIX[0][2], VIEW_MATRIX[1][2], VIEW_MATRIX[2][2])) * 2.0 / abs(PROJECTION_MATRIX[1][1]);
    float apart = spacing / max(1e-9, perPixel * length(toEye));
    strength = max(always, clamp(apart / from - 1.0, 0.0, 1.0));
    here += toEye * lift;
    POINT_SIZE = pointSize;
    POSITION = VIEWPROJECTION_MATRIX * vec4(here, 1.0);
}
