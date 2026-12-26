#pragma once

#include <memory>
#include <utility>
#include <vector>

#include "blend.h"

// blendDistance() for asking at many places, on any thread, of a blend and of
// others that differ from it in a number or two (see matchmoves.h).
class BlendField {
public:
    explicit BlendField(const Blend &blend);
    ~BlendField();

    // What has a say about a place: only a few parts of many are near it.
    using Pieces = std::vector<std::pair<int, int>>;
    Pieces near(const BlendVector &place) const;
    // `way` gets the way it grows, one long.
    double at(const BlendVector &place, const Pieces &pieces, BlendVector *way = nullptr) const;
    // Which parts of the blend those are of is told by the first of each pair.
    int partOf(int copy) const;
    // Whether the pieces of one are those of the other, moved or changed.
    bool isLike(const BlendField &other) const;

private:
    struct Inside;
    std::unique_ptr<const Inside> m;
};
