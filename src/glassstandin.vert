VARYING vec4 place;

void MAIN()
{
    place = MODELVIEWPROJECTION_MATRIX * vec4(VERTEX, 1.0);
    POSITION = place;
}
