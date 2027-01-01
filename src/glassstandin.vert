VARYING vec4 drawnAt;
VARYING vec2 uvs;

void MAIN()
{
    uvs = UV0;
    drawnAt = MODELVIEWPROJECTION_MATRIX * vec4(VERTEX, 1.0);
    POSITION = drawnAt;
}
