// The ground grid, drawn a hair beyond the ground, away from the eye: a face
// lying on the ground (a plane at y = 0) then always hides the lines under
// it, rather than the two flickering as they tie in depth. The step grows
// with the distance from the eye, as the depth buffer coarsens and a pixel
// covers more ground, and seen along the ground it parts the lines from the
// face by more again (the step over the sine of the angle), just where the
// two tie worst. It only ever lets an object a hair below the ground show
// over the lines, never the lines over an object above them; at a fraction
// of a percent of the distance the grid doesn't visibly move.
VARYING vec4 lineColor;

void MAIN()
{
    lineColor = COLOR;
    vec4 world = MODEL_MATRIX * vec4(VERTEX, 1.0);
    float away = CAMERA_POSITION.y >= world.y ? -1.0 : 1.0;
    world.y += away * groundStep * distance(CAMERA_POSITION, world.xyz);
    POSITION = VIEWPROJECTION_MATRIX * world;
}
