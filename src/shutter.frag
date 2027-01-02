// The two steps of adding up moments (see ShutterEffect.qml), in one program
// that is told which to do, for the reason that the glow's are (see glow.frag).

// The light so far and this moment's share of it. What is held is nothing yet
// at the first, and may be anything, so it isn't read then. The pixel itself is
// read, unfiltered: some drivers' filters are a hair off even at its middle.
vec4 added()
{
    ivec2 at = ivec2(floor(INPUT_UV * INPUT_SIZE));
    vec4 light = share > 0.0 ? texelFetch(INPUT, at, 0) * share : vec4(0.0);
    return first ? light : texelFetch(held, at, 0) + light;
}

// The sum as it is.
vec4 kept()
{
    return texelFetch(now, ivec2(floor(INPUT_UV * vec2(textureSize(now, 0)))), 0);
}

void MAIN()
{
    FRAGCOLOR = keeps ? kept() : added();
}
