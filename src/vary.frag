// A surface that varies by itself (see vary.h), over all that ObjectMaterial.qml
// has. One machine for every material: the formulas come as steps, in a picture
// of numbers (varysteps.h says what each does), so no other material and no other
// number needs a shader of its own. What is here from "The machine" on is line for
// line what varysteps.cpp and varynoise.h have.
//
// CMakeLists.txt writes the kinds of it there are: with a coat, with glass, with
// holes, as each of those costs whatever has it more.
#define OWN_GLOW 1
vec4 ownGlow() { return glowSaid; }

VARYING vec3 varyPlace;
VARYING vec3 varyFacing;
VARYING vec3 varyUp;
VARYING vec3 varyOwn;
VARYING vec3 varyBase;
VARYING vec4 varyPaintedA;
VARYING vec4 varyPaintedB;

vec3 lin(vec3 c) { return mix(pow((c + 0.055) / 1.055, vec3(2.4)), c / 12.92, vec3(lessThanEqual(c, vec3(0.04045)))); }

// The machine. A number is a vec3: itself, and how fast it changes across the
// picture and down it.
const float MOST = 1e15;
const float LEAST = 1e-20;
const float FARTHEST = 1e6;
const float RADIANS = 0.017453292519943295;

vec3 placeV, placeX, placeY;
vec4 knownV, knownX, knownY; // The height, how far it faces up, and the object's number.
vec4 paintedAX, paintedAY, paintedBX, paintedBY;
vec3 kept0, kept1, kept2, kept3;
float share;
vec2 shareBy;
vec3 lookColor;
float lookRough, lookMetal, lookGlow;
vec3 lookHeight;

vec3 heldAt(vec3 x) { return clamp(x, vec3(-MOST), vec3(MOST)); }

uint stirred(uint h, uint k)
{
    k *= 0xcc9e2d51u;
    k = (k << 15u) | (k >> 17u);
    h ^= k * 0x1b873593u;
    h = (h << 13u) | (h >> 19u);
    return h * 5u + 0xe6546b64u;
}
float settled(uint h)
{
    h ^= h >> 16u;
    h *= 0x85ebca6bu;
    h ^= h >> 13u;
    h *= 0xc2b2ae35u;
    h ^= h >> 16u;
    return float(h >> 8u) * (1.0 / 16777216.0);
}

vec4 mixed(uvec4 h)
{
    h ^= h >> 15u;
    h *= 0xd36du;
    h ^= h >> 13u;
    h *= 0xb4b5u;
    h ^= h >> 14u;
    h *= 0xca4du;
    h ^= h >> 16u;
    return vec4(h >> 8u) * (1.0 / 16777216.0);
}

// Noise finer than a pixel fades to its mean, which is 0, or it would shimmer.
vec3 noisy(vec3 at, vec3 byX, vec3 byY)
{
    float fine = sqrt(max(dot(byX, byX), dot(byY, byY)));
    if (fine >= 1.2)
        return vec3(0.0);
    vec3 held = clamp(at, vec3(-FARTHEST), vec3(FARTHEST));
    vec3 whole = floor(held);
    vec3 t = held - whole;
    vec3 w = t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
    vec3 d = 30.0 * t * t * (t - 1.0) * (t - 1.0);
    uvec3 low = uvec3(ivec3(whole)) * uvec3(0x9e3779b1u, 0x85ebca77u, 0xc2b2ae3du);
    uvec4 four = low.x + low.y + low.z + 0x2f0b4c47u + uvec4(0u, 0x9e3779b1u, 0x85ebca77u, 0x9e3779b1u + 0x85ebca77u);
    vec4 c = mixed(four);
    vec4 up = mixed(four + 0xc2b2ae3du) - c;
    vec4 m = c + up * w.z;
    vec2 r = m.xy + (m.zw - m.xy) * w.y;
    vec2 u = up.xy + (up.zw - up.xy) * w.y;
    vec2 y = m.zw - m.xy;
    vec3 slope = vec3((r.y - r.x) * d.x, (y.x + (y.y - y.x) * w.x) * d.y, (u.x + (u.y - u.x) * w.x) * d.z) * 2.0;
    vec3 made = vec3((r.x + (r.y - r.x) * w.x) * 2.0 - 1.0, dot(slope, byX), dot(slope, byY));
    return made * (1.0 - smoothstep(0.4, 1.2, fine));
}

float randomOf(vec3 at)
{
    vec3 near = floor(at * 1024.0 + 0.5) / 1024.0;
    uint h = 0x71c3a9d5u;
    h = stirred(h, near.x == 0.0 ? 0u : floatBitsToUint(near.x));
    h = stirred(h, near.y == 0.0 ? 0u : floatBitsToUint(near.y));
    h = stirred(h, near.z == 0.0 ? 0u : floatBitsToUint(near.z));
    return settled(h);
}

float power(float a, float b)
{
    if (b == 0.0)
        return 1.0;
    if (abs(a) < LEAST)
        return 0.0;
    float whole = floor(b);
    if (a < 0.0 && whole != b)
        return 0.0;
    float size = exp2(clamp(b * log2(abs(a)), -60.0, 60.0));
    return a < 0.0 && whole - 2.0 * floor(whole / 2.0) == 1.0 ? -size : size;
}

float sine(float angle)
{
    angle = clamp(angle, -FARTHEST, FARTHEST);
    return sin((angle - 360.0 * floor(angle / 360.0)) * RADIANS);
}
float cosine(float angle) { return sine(clamp(angle, -FARTHEST, FARTHEST) + 90.0); }

vec3 along(float v, float by, vec3 x) { return vec3(v, by * x.yz); }

vec3 keptAt(int i) { return i < 2 ? (i < 1 ? kept0 : kept1) : (i < 3 ? kept2 : kept3); }

// Places count from 1 here.
void keep(int at, vec3 v)
{
    if (at < 3) {
        if (at < 2)
            kept0 = v;
        else
            kept1 = v;
    } else if (at < 4) {
        kept2 = v;
    } else {
        kept3 = v;
    }
}

vec3 inputAt(int i)
{
    if (i < 3)
        return i < 1 ? vec3(placeV.x, placeX.x, placeY.x) : i < 2 ? vec3(placeV.y, placeX.y, placeY.y) : vec3(placeV.z, placeX.z, placeY.z);
    if (i < 8) {
        vec4 one = vec4(equal(ivec4(i - 3), ivec4(0, 1, 2, 3)));
        return vec3(dot(knownV, one), dot(knownX, one), dot(knownY, one));
    }
    vec4 one = vec4(equal(ivec4(i & 3), ivec4(0, 1, 2, 3)));
    return i < 12 ? vec3(dot(varyPaintedA, one), dot(paintedAX, one), dot(paintedAY, one))
                  : vec3(dot(varyPaintedB, one), dot(paintedBX, one), dot(paintedBY, one));
}

vec3 smoothed(vec3 from, vec3 to, vec3 x)
{
    float wide = to.x - from.x;
    if (abs(wide) < LEAST)
        return vec3(x.x >= to.x ? 1.0 : 0.0, 0.0, 0.0);
    float t = (x.x - from.x) / wide;
    if (t <= 0.0 || t >= 1.0)
        return vec3(t <= 0.0 ? 0.0 : 1.0, 0.0, 0.0);
    return vec3(t * t * (3.0 - 2.0 * t), 6.0 * t * (1.0 - t) / wide * (x.yz - from.yz - t * (to.yz - from.yz)));
}
vec3 quotient(vec3 x, vec3 y)
{
    if (abs(y.x) < LEAST)
        return vec3(0.0);
    float q = clamp(x.x / y.x, -MOST, MOST);
    return vec3(q, (x.yz - q * y.yz) / y.x);
}
vec3 remainder(vec3 x, vec3 y)
{
    if (abs(y.x) < LEAST)
        return vec3(0.0);
    float q = x.x / y.x;
    return abs(q) > FARTHEST ? vec3(0.0) : x - y * floor(q);
}
vec3 raised(vec3 x, vec3 y)
{
    float p = power(x.x, y.x);
    if (abs(x.x) < LEAST)
        return vec3(p, y.x == 1.0 ? x.yz : vec2(0.0));
    return vec3(p, y.x * p / x.x * x.yz + (x.x > 0.0 ? p * log(x.x) : 0.0) * y.yz);
}
vec3 angleTo(vec3 x, vec3 y)
{
    float around = x.x * x.x + y.x * y.x;
    if (around < LEAST)
        return vec3(around > 0.0 ? atan(x.x, y.x) / RADIANS : 0.0, 0.0, 0.0);
    return vec3(atan(x.x, y.x) / RADIANS, (x.yz * y.x - y.yz * x.x) / (around * RADIANS));
}
vec3 whether(bool so) { return vec3(so ? 1.0 : 0.0, 0.0, 0.0); }

vec3 two(int op, vec3 x, vec3 w)
{
    if (op < 15) {
        if (op < 11)
            return op < 8 ? vec3(x.x * w.x, x.yz * w.x + x.x * w.yz) : op < 9 ? x + w : op < 10 ? x - w : w - x;
        return op < 12 ? quotient(x, w) : op < 13 ? quotient(w, x) : op < 14 ? (w.x < x.x ? w : x) : (w.x > x.x ? w : x);
    }
    if (op < 21) {
        if (op < 17)
            return op < 16 ? raised(x, w) : raised(w, x);
        return op < 18 ? remainder(x, w) : op < 19 ? remainder(w, x) : op < 20 ? angleTo(x, w) : angleTo(w, x);
    }
    if (op < 25) {
        // An edge is as soft as the pixel is wide, or it would be jagged.
        vec3 far = op < 23 ? w - x : x - w;
        float wide = length(far.yz);
        if (wide > 0.0 && abs(far.x) < wide * 0.5)
            return vec3(far.x / wide + 0.5, 0.0, 0.0);
        return whether(op < 22 ? x.x < w.x : op < 23 ? x.x <= w.x : op < 24 ? x.x > w.x : x.x >= w.x);
    }
    return whether(op < 26 ? x.x == w.x : op < 27 ? x.x != w.x : op < 28 ? x.x != 0.0 && w.x != 0.0 : x.x != 0.0 || w.x != 0.0);
}
vec3 one(int op, vec3 x)
{
    if (op < 36) {
        if (op < 30)
            return whether(x.x == 0.0);
        if (op < 31)
            return along(sine(x.x), cosine(x.x) * RADIANS, x);
        if (op < 32)
            return along(cosine(x.x), -sine(x.x) * RADIANS, x);
        if (op < 33) {
            float under = cosine(x.x);
            return abs(under) < 1e-6 ? vec3(0.0) : along(sine(x.x) / under, RADIANS / (under * under), x);
        }
        if (op < 35) {
            if (abs(x.x) > 1.0)
                return vec3(0.0);
            float by = 1.0 / (RADIANS * max(1e-3, sqrt(1.0 - x.x * x.x)));
            return op < 34 ? along(asin(x.x) / RADIANS, by, x) : along(acos(x.x) / RADIANS, -by, x);
        }
        return along(atan(x.x) / RADIANS, 1.0 / (RADIANS * (1.0 + min(x.x * x.x, 1e30))), x);
    }
    if (op < 40) {
        if (op < 37)
            return x.x < 0.0 ? vec3(0.0) : along(sqrt(x.x), x.x > LEAST ? 0.5 / sqrt(x.x) : 0.0, x);
        return op < 38 ? (x.x < 0.0 ? -x : x) : op < 39 ? vec3(x.x > 0.0 ? 1.0 : x.x < 0.0 ? -1.0 : 0.0, 0.0, 0.0) : vec3(floor(x.x), 0.0, 0.0);
    }
    if (op < 42)
        return vec3(op < 41 ? ceil(x.x) : floor(x.x + 0.5), 0.0, 0.0);
    if (op < 43) {
        float e = exp(clamp(x.x, -80.0, 40.0));
        return along(e, e, x);
    }
    return x.x < LEAST ? vec3(0.0) : along(log(x.x), 1.0 / x.x, x);
}

vec4 stepAt(int i) { return texelFetch(stepsTex, ivec2(i, 0), 0); }

void work()
{
    vec3 v = vec3(0.0);
    int count = int(stepCount + 0.5);
    share = 1.0;
    shareBy = vec2(0.0);
    for (int i = 0; i < count; ++i) {
        vec4 said = stepAt(i);
        int op = int(said.x);
        int after = 0;
        if (op >= 64) {
            keep((op >> 6) & 7, v);
            after = op >> 9;
            op &= 63;
        }
        if (op < 6) {
            if (op == 1) {
                // v as it is.
            } else if (op == 0) {
                v = inputAt(int(said.y));
            } else if (op == 2) {
                v = noisy(placeV * said.y, placeX * said.y, placeY * said.y);
            } else if (op == 3) {
                mat3 rows;
                vec3 off;
                for (int k = 0; k < 3; ++k) {
                    vec4 row = stepAt(++i);
                    rows[k] = row.xyz;
                    off[k] = row.w;
                }
                v = noisy(placeV * rows + off, placeX * rows, placeY * rows);
            } else {
                int code = int(said.y);
                int many = code & 3;
                vec3 a = many > 1 ? keptAt((code >> 2) & 7) : v;
                vec3 b = many > 2 ? keptAt(code >> 5) : many > 1 ? v : vec3(0.0);
                vec3 c = many > 2 ? v : vec3(0.0);
                v = op == 4 ? noisy(vec3(a.x, b.x, c.x), vec3(a.y, b.y, c.y), vec3(a.z, b.z, c.z)) : vec3(randomOf(vec3(a.x, b.x, c.x)), 0.0, 0.0);
            }
            v = heldAt(v * said.z + vec3(said.w, 0.0, 0.0));
            if (after > 0) {
                vec3 w = keptAt((after - 1) & 3);
                v = heldAt(after > 4 ? vec3(v.x * w.x, v.yz * w.x + v.x * w.yz) : v + w);
            }
        } else if (op == 6) {
            keep(int(said.y) + 1, v);
        } else if (op < 29) {
            int from = int(said.w);
            vec3 w = said.w < 0.0 ? vec3(said.z, 0.0, 0.0) : (from < 4 ? keptAt(from) : inputAt(from - 4)) * said.z;
            v = heldAt(two(op, v, w));
        } else if (op < 44) {
            v = heldAt(one(op, v));
        } else if (op < 48) {
            if (op == 44)
                v = v.x < said.z ? vec3(said.z, 0.0, 0.0) : v.x > said.w ? vec3(said.w, 0.0, 0.0) : v;
            else if (op == 45)
                v = smoothed(vec3(said.z, 0.0, 0.0), vec3(said.w, 0.0, 0.0), v);
            else if (op == 46)
                v = smoothed(keptAt(int(said.z)), keptAt(int(said.w)), v);
            else if (keptAt(int(said.z)).x != 0.0)
                v = keptAt(int(said.w));
        } else if (op < 50) {
            bool part = op == 48 && v.x > 0.0 && v.x < 1.0;
            share = op == 48 ? clamp(v.x, 0.0, 1.0) : 1.0;
            shareBy = part ? v.yz : vec2(0.0);
        } else if (op == 50) {
            lookColor += (said.yzw - lookColor) * share;
        } else if (op == 51) {
            int stops = int(said.y);
            vec4 low = stepAt(i + 1);
            vec4 high = low;
            for (int k = 1; k <= stops; ++k) {
                high = stepAt(i + k);
                if (high.x > v.x)
                    break;
                low = high;
            }
            float wide = high.x - low.x;
            float on = wide > 0.0 ? clamp((v.x - low.x) / wide, 0.0, 1.0) : 0.0;
            lookColor += (mix(low.yzw, high.yzw, on) - lookColor) * share;
            i += stops;
        } else if (op == 52) {
            int first = int(said.y);
            lookColor += (vec3(inputAt(first).x, inputAt(first + 1).x, inputAt(first + 2).x) - lookColor) * share;
        } else if (op == 53) {
            lookRough += (clamp(v.x, 0.0, 1.0) - lookRough) * share;
        } else if (op == 54) {
            lookMetal += (clamp(v.x, 0.0, 1.0) - lookMetal) * share;
        } else if (op == 55) {
            lookGlow += (clamp(v.x, 0.0, 1000.0) - lookGlow) * share;
        } else {
            lookHeight = heldAt(lookHeight + vec3(v.x * share, v.yz * share + v.x * shareBy));
        }
    }
}

void MAIN()
{
    // The shadow is thrown by one of the strips' Models for all of them.
#if QSSG_ENABLE_ORTHO_SHADOW_PASS || QSSG_ENABLE_PERSPECTIVE_SHADOW_PASS
    if (gone > 0.5)
        discard;
#else
    // A picture so large that this would keep the graphics card from all else is
    // drawn in strips, each by a Model of its own (see VariedSurface.qml).
    if (gone > 0.5 || (strips > 1.5 && abs(mod(floor(FRAGCOORD.y / stripTall), strips) - strip) > 0.5))
        discard;
#endif
    vec4 base = vec4(varyBase, 1.0);
    vec4 image = vec4(1.0);
    if (hasColor > 0.5) {
        image = texture(colorTex, UV0);
        base.rgb *= lin(image.rgb);
    }
@HOLES@
    // Where it is only asked what is there, nothing of its look is worked out.
#if QSSG_ENABLE_DEPTH_PASS || QSSG_ENABLE_OPAQUE_DEPTH_PRE_PASS || QSSG_ENABLE_ORTHO_SHADOW_PASS || QSSG_ENABLE_PERSPECTIVE_SHADOW_PASS
    BASE_COLOR = vec4(base.rgb, base.a * there);
    return;
#endif
    float metal = metalAmount;
    if (hasMetal > 0.5)
        metal = clamp(metal * texture(metalTex, UV0).r, 0.0, 1.0);
    float rough = roughAmount;
    if (hasRough > 0.5)
        rough *= texture(roughTex, UV0).r;

    placeV = varyPlace;
    placeX = dFdx(varyPlace);
    placeY = dFdy(varyPlace);
    vec3 faces = normalize(varyFacing);
    knownV = vec4(varyOwn.x, dot(faces, varyUp), floor(varyOwn.y + 0.5), 0.0);
    knownX = vec4(dFdx(knownV.xy), 0.0, 0.0);
    knownY = vec4(dFdy(knownV.xy), 0.0, 0.0);
    paintedAX = dFdx(varyPaintedA);
    paintedAY = dFdy(varyPaintedA);
    paintedBX = dFdx(varyPaintedB);
    paintedBY = dFdy(varyPaintedB);
    kept0 = kept1 = kept2 = kept3 = vec3(0.0);
    lookColor = base.rgb;
    lookRough = clamp(rough, 0.0, 1.0);
    lookMetal = metal;
    lookGlow = glowAmount;
    lookHeight = vec3(0.0);
    work();

    BASE_COLOR = vec4(lookColor * varyOwn.z, base.a * there);
    SPECULAR_AMOUNT = 1.0;
    METALNESS = lookMetal * metalShown;
    ROUGHNESS = lookRough;
    if (hasOcclusion > 0.5)
        OCCLUSION_AMOUNT = texture(occlusionTex, UV0).r;
    EMISSIVE_COLOR = (hasGlow > 0.5 ? lin(texture(glowTex, UV0).rgb) : lookColor) * lookGlow * glowShown;
    vec3 upright = NORMAL;
    if (hasNormal > 0.5)
        upright = normalize(mat3(TANGENT, BINORMAL, NORMAL) * (texture(normalTex, UV0).xyz * 2.0 - vec3(1.0)));
    if (hasBumps > 0.5) {
        vec3 across = dFdx(VAR_WORLD_POSITION);
        vec3 down = dFdy(VAR_WORLD_POSITION);
        vec3 first = cross(down, upright);
        vec3 second = cross(upright, across);
        float area = dot(across, first);
        // The height is in scene units, and the scene may be drawn larger.
        vec3 slope = (first * lookHeight.y + second * lookHeight.z) * (area < 0.0 ? -1.0 : 1.0) * drawnLarger;
        vec3 made = upright * abs(area) - slope;
        float size = length(made);
        if (size > 0.0)
            upright = made / size;
    }
    NORMAL = upright;
@COAT@
@GLASS@
}
