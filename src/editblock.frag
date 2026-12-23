// The colour multiplied by its opacity, as the blending takes it.
VARYING float strength;
void MAIN()
{
    FRAGCOLOR = vec4(lineColor.rgb * strength, strength);
}
