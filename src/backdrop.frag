// What is seen behind the scene: the panorama itself, in place of the soft
// cube that lights the scene.
void MAIN()
{
    vec4 frame = texture(INPUT, INPUT_UV);
    vec2 at = INPUT_UV * 2.0 - 1.0;
    if (FRAMEBUFFER_Y_UP < 0.5)
        at.y = -at.y;
    vec3 way = normalize(ahead + across * at.x + upward * at.y);
    // Where Panorama::radiance() has it (envprobe.h).
    float around = atan(-way.z, -way.x) / 6.28318531;
    float up = asin(clamp(way.y, -1.0, 1.0)) / 3.14159265;
    vec3 light = textureLod(panorama, vec2(fract(around), 0.5 + up), 0.0).rgb * strength;
    // As Quick 3D itself eases what a probe gives.
    light = vec3(1.0) - exp(-light);
    // The frame is clear where nothing is, and partly so at an edge. With
    // glass in the scene it isn't, as that must have something behind it to
    // bend, so then it goes wherever nothing is nearer.
    if (covered > 0.5)
        frame = texture(DEPTH_TEXTURE, INPUT_UV).r >= 1.0 ? vec4(light, 1.0) : frame;
    else
        frame = vec4(frame.rgb + light * (1.0 - frame.a), 1.0);
    FRAGCOLOR = frame;
}
