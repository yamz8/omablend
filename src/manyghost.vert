// glassghost.vert, which says what is done here, for many drawn in one go.
VARYING vec2 uvs;

void MAIN()
{
    uvs = UV0;
    vec4 here = VIEWPROJECTION_MATRIX * vec4(eye, 1.0);
    vec4 on = VIEWPROJECTION_MATRIX * vec4(eye + ahead, 1.0);
    float slack = 1.0e-4 * (1.0 + length(eye));
    bool level = abs(here.w - 1.0) < 1.0e-5 && abs(on.w - 1.0) < 1.0e-5;
    bool own = level ? abs(here.x) + abs(here.y) + abs(on.x) + abs(on.y) < slack
                     : abs(here.x) + abs(here.y) + abs(here.w) < slack;
    POSITION = own ? vec4(2.0, 2.0, 2.0, 1.0) : INSTANCE_MODELVIEWPROJECTION_MATRIX * vec4(VERTEX, 1.0);
}
