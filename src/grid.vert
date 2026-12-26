// The ground grid, drawn a little further from the eye along the line of
// sight than it is: each line stays on the very same pixels, but a face lying
// on the ground (a plane at y = 0) is then always in front of it and hides
// it, rather than the two flickering as they tie in depth. The push is what
// a step of groundStep times the distance below the ground would part them
// by along that line: it grows with the distance, as the depth buffer
// coarsens and a pixel covers more ground, and more again as the view skims
// the ground, where the two tie worst. It only ever lets an object a hair
// below the ground show over the lines, never the lines over an object
// above them. Lines seen exactly edge on are held to twice their distance.
VARYING vec4 lineColor;

void MAIN()
{
    lineColor = COLOR;
    vec3 world = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
    vec3 sight = world - CAMERA_POSITION;
    // Without perspective all are seen one way, as if from as far off as the
    // view is high.
    if (PROJECTION_MATRIX[3][3] > 0.5)
        sight = -normalize(vec3(VIEW_MATRIX[0][2], VIEW_MATRIX[1][2], VIEW_MATRIX[2][2])) * 2.0 / abs(PROJECTION_MATRIX[1][1]);
    float height = max(abs(sight.y), 1e-4);
    float push = min(groundStep * length(sight) / height, 1.0);
    POSITION = VIEWPROJECTION_MATRIX * vec4(PROJECTION_MATRIX[3][3] > 0.5 ? world + sight * push : CAMERA_POSITION + sight * (1.0 + push), 1.0);
}
