// Edit mode's chosen faces, and a very large mesh's edges and vertices drawn
// as plain lines and points: a little nearer the eye than the surface they lie
// on, so it doesn't hide them.
void MAIN()
{
    vec3 here = (toScene * vec4(VERTEX, 1.0)).xyz;
    vec3 toEye = CAMERA_POSITION - here;
    // Without perspective all lines of sight are one way. What is laid on a
    // surface comes nearer by a share of the view's height, and what is
    // to be in front of things, by one of the way to where the camera is: its
    // eye is drawn 200 times that height farther back (see ParallelCamera.qml).
    if (PROJECTION_MATRIX[3][3] > 0.5) {
        vec3 back = normalize(vec3(VIEW_MATRIX[0][2], VIEW_MATRIX[1][2], VIEW_MATRIX[2][2]));
        float high = 2.0 / abs(PROJECTION_MATRIX[1][1]);
        toEye = back * (lift < 0.1 ? high : max(0.0, dot(toEye, back) - 200.0 * high));
    }
    here += toEye * lift;
    POINT_SIZE = pointSize;
    POSITION = VIEWPROJECTION_MATRIX * vec4(here, 1.0);
}
