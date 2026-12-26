// The light so far and this moment's share of it. What is held is nothing yet
// at the first, and may be anything, so it isn't read then. The pixel itself is
// read, unfiltered: some drivers' filters are a hair off even at its middle.
void MAIN()
{
    ivec2 at = ivec2(floor(INPUT_UV * INPUT_SIZE));
    vec4 light = share > 0.0 ? texelFetch(INPUT, at, 0) * share : vec4(0.0);
    FRAGCOLOR = first ? light : texelFetch(held, at, 0) + light;
}
