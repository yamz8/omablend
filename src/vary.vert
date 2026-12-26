// What a material that varies has to know of a place (see vary.h): where it is on
// the object at rest and how it faces there, how the object stands, and what is
// painted. All of it is said by each corner, so that it goes with the surface
// whatever bends or moves it.
//
// Objects drawn together (objectgroups.h) have in their INSTANCE_DATA which way is
// up for each, its number and its colour; one alone has the same as properties.
VARYING vec3 varyPlace;
VARYING vec3 varyFacing;
VARYING vec3 varyUp;
VARYING vec3 varyOwn; // The height, the object's number, and what a brush darkens.
VARYING vec3 varyBase;
VARYING vec4 varyPaintedA;
VARYING vec4 varyPaintedB;

vec4 cornerOf(int at)
{
    int wide = textureSize(pointsTex, 0).x;
    return texelFetch(pointsTex, ivec2(at % wide, at / wide), 0);
}

float light(float c) { return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }

void MAIN()
{
    vec3 place = VERTEX;
    vec3 facing = NORMAL;
    varyPaintedA = vec4(0.0);
    varyPaintedB = vec4(0.0);
    if (hasPoints > 0.5) {
        int at = int(UV1.x + 0.5) * 4;
        place = cornerOf(at).xyz;
        facing = cornerOf(at + 1).xyz;
        varyPaintedA = cornerOf(at + 2);
        varyPaintedB = cornerOf(at + 3);
    }
    vec3 size = standScale;
    vec3 up = standUp;
    vec3 base = own.rgb; // Made linear on its way here.
    float number = standNumber;
    float shade = COLOR.r;
@COPIES@
    varyPlace = place * size;
    varyOwn = vec3((place.y - standLow) * standTall, number, shade);
    // Across a surface that is stretched its normal is as much shorter, and the
    // length is taken off again where it is looked at.
    varyFacing = facing / size;
    varyUp = up;
    varyBase = base;
}
