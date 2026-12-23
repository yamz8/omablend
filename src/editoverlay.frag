// Edit mode's edges, vertices and faces, in one colour, unlit.
void MAIN()
{
    FRAGCOLOR = vec4(lineColor.rgb * lineColor.a, lineColor.a);
}
