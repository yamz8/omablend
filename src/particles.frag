// The colour and glow of a particle that is a ball, a streak or flat, lit as
// any other surface is.
VARYING vec3 tint;
VARYING vec2 own;
VARYING vec2 across;

void MAIN()
{
    // The colour as much of it as there is: that is how it is laid over what
    // is behind it, and a shine off it stays whole.
    BASE_COLOR = vec4(tint * clear, clear);
    ROUGHNESS = dullness;
    METALNESS = metal;
    EMISSIVE_COLOR = tint * own.x * shining;
}
