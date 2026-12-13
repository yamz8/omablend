// One direction of a Gaussian blur, nine taps read as five by sampling
// between pixels.
void MAIN()
{
    vec2 delta = blurDirection / INPUT_SIZE;
    vec3 sum = texture(INPUT, INPUT_UV).rgb * 0.2270270270;
    sum += texture(INPUT, INPUT_UV + delta * 1.3846153846).rgb * 0.3162162162;
    sum += texture(INPUT, INPUT_UV - delta * 1.3846153846).rgb * 0.3162162162;
    sum += texture(INPUT, INPUT_UV + delta * 3.2307692308).rgb * 0.0702702703;
    sum += texture(INPUT, INPUT_UV - delta * 3.2307692308).rgb * 0.0702702703;
    FRAGCOLOR = vec4(sum, 1.0);
}
