// Edit mode's edges and vertices, each a flat piece facing the eye, as wide on
// screen as it should be however far away it is. The geometry never changes
// as the view turns: each corner knows where its piece runs and which corner
// it is, and is put in place here.
//
// VERTEX is this end of the edge and NORMAL the other (the same point, for a
// vertex's square). UV0.x is the corner: 0 and 1 the two sides of an edge at
// this end, 2 to 5 a square's corners. UV0.y is how far a vertex is from its
// nearest neighbour on the mesh, or 0 where that doesn't matter: where they are
// dense its square is smaller, so the mesh still shows between them.
void MAIN()
{
    // From an eye without perspective every line of sight goes the same way, and
    // all is as if as far off as the view is high.
    bool level = PROJECTION_MATRIX[3][3] > 0.5;
    vec3 back = normalize(vec3(VIEW_MATRIX[0][2], VIEW_MATRIX[1][2], VIEW_MATRIX[2][2])) * 2.0 / abs(PROJECTION_MATRIX[1][1]);
    vec3 here = (toScene * vec4(VERTEX, 1.0)).xyz;
    vec3 there = (toScene * vec4(NORMAL, 1.0)).xyz;
    // A little nearer the eye, so the surface it lies on doesn't hide it.
    here += (level ? back : CAMERA_POSITION - here) * lift;
    there += (level ? back : CAMERA_POSITION - there) * lift;
    float reach = 0.5 * perPixel * length(level ? back : CAMERA_POSITION - here);
    int corner = int(UV0.x + 0.5);
    if (corner < 2) {
        // Square to the line of sight at the edge's middle.
        vec3 side = cross(there - here, level ? back : CAMERA_POSITION - (here + there) * 0.5);
        float size = length(side);
        side = size > 1e-12 ? side / size : vec3(0.0);
        here += side * edgeWidth * reach * (corner == 0 ? 1.0 : -1.0);
    } else {
        vec3 right = vec3(VIEW_MATRIX[0][0], VIEW_MATRIX[1][0], VIEW_MATRIX[2][0]);
        vec3 up = vec3(VIEW_MATRIX[0][1], VIEW_MATRIX[1][1], VIEW_MATRIX[2][1]);
        float across = corner == 3 || corner == 4 ? 1.0 : -1.0;
        float along = corner >= 4 ? 1.0 : -1.0;
        // Squares lie over the edges that meet at them.
        here += (level ? back : CAMERA_POSITION - here) * 0.002;
        float size = vertexSize;
        if (UV0.y > 0.0) {
            float grown = (length(toScene[0].xyz) + length(toScene[1].xyz) + length(toScene[2].xyz)) / 3.0;
            float apart = UV0.y * grown / (2.0 * reach);
            size = clamp(apart * 0.28, vertexSize * 0.4, vertexSize);
        }
        here += (right * across + up * along) * size * reach;
    }
    POSITION = VIEWPROJECTION_MATRIX * vec4(here, 1.0);
}
