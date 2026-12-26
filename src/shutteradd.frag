// The light so far and this moment's share of it. What is held is nothing yet
// at the first, and may be anything, so it isn't read then.
void MAIN()
{
    vec4 light = share > 0.0 ? texture(INPUT, INPUT_UV) * share : vec4(0.0);
    FRAGCOLOR = first ? light : texture(held, INPUT_UV) + light;
}
