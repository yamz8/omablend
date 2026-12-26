#pragma once

#include <functional>
#include <memory>
#include <vector>

#include "pathparts.h"
#include "pathscene.h"

// What baking (bake.h) asks of the traced scene: not what an eye sees, but what
// is at a place of a surface, how open it lies and what light falls there. In
// pathtrace.cpp, as it is the render's own tracer that answers, so that what is
// baked is what a traced render shows.
namespace PathTrace {

class Baker {
public:
    // What was found on a surface. Colours are linear, and directions the
    // scene's.
    struct Found {
        // How much of it is there: 0 for nothing at all, and less than 1
        // where a texture leaves some of it out. The rest is the mean of what
        // is there, by its share.
        float share = 0;
        // Whether there was a surface at all, though it may be a clear part.
        bool met = false;
        parts::V3 color, glow, normal;
        float metallic = 0, roughness = 0;
        // Of the surface that there is most of: where it is, and the way its
        // triangle and its rounded form face, without a picture's bumps.
        int body = -1;
        parts::V3 point, flat, smooth;
    };

    // The surfaces that are baked, bodies of meshes alone. `around` is the
    // scene they stand in, for the light that falls on them, or null when
    // that isn't asked: its first bodies are those same ones.
    Baker(const SceneCopy &surfaces, const SceneCopy *around, const std::function<bool()> &stopped);
    ~Baker();
    // A sentence when it can't be used, or empty; stopped, when it was.
    QString problem() const;
    bool stopped() const;

    // What there is at a place of a body, whose triangle faces that way.
    Found at(int body, parts::V3 point, parts::V3 flat) const;
    // What a ray meets first that is no farther than that, going on through
    // clear parts. The back of a surface counts only where the ray meets no
    // front, as it began inside something then.
    Found along(parts::V3 origin, parts::V3 way, float distance) const;

    // How far a ray that leaves a place of a surface goes before it meets
    // anything, up to that distance.
    float room(parts::V3 point, parts::V3 flat, parts::V3 way, float distance) const;

    // Whether light from this side, picked evenly by how much it would light,
    // gets to the surface from farther than that: their mean is how open it is.
    bool open(const Found &found, float distance, parts::Sampler &sampler) const;
    // One path's worth of the light that falls on the surface as if it were
    // matte and white, or, `whole`, of all it sends straight out: its colour,
    // what it mirrors and what glows with it.
    parts::V3 light(const Found &found, bool whole, parts::Sampler &sampler) const;

private:
    struct Inside;
    std::unique_ptr<Inside> m;
};

} // namespace PathTrace
