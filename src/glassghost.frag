VARYING vec2 uvs;

void MAIN()
{
    // What isn't there casts no shadow.
    if (cutoff >= 0.0 && texture(holes, uvs).a < cutoff)
        discard;
    BASE_COLOR = vec4(0.0, 0.0, 0.0, 1.0);
}
