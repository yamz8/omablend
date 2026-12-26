#include "recipe.h"

#include <algorithm>

// The kinds of node a recipe can have (see recipe.h).

const QVector<RecipeNodeKind> &recipeNodes() {
    using T = RecipeTakes;
    using K = RecipeNodeKind;
    static const char *const eachPlace = "index total t x y z";
    static const char *const eachPoint = "index total x y z nx ny nz";
    static const char *const eachFace = "index total x y z nx ny nz height up";
    static const RecipeField size{"size", T::Size, "1", "how large, one number or [x, y, z]"};
    static const RecipeField inside{"inside", T::Mesh, "", "only those with their middle in this closed shape"};
    static const RecipeField near{"near", T::Mesh, "", "only those by this shape, or in it"};
    static const RecipeField within{"within", T::Number, "", "how far from near"};
    static const RecipeField at{"at", T::Vector, "[0, 0, 0]", "where its middle is"};
    static const QVector<RecipeNodeKind> all = [] {
        QVector<RecipeNodeKind> kinds{
            {"number", K::Number, "a number worked out once, for other formulas to name", "", {{"value", T::Number, nullptr, "the number"}}},
            {"object", K::Mesh, "another object's shape, where it stands", "", {{"input", T::Input, nullptr, "an input that is an object"}}},
            {"curve", K::Places, "the path of another object made from a curve", "", {{"input", T::Input, nullptr, "an input that is an object"}}}};
        static const struct {
            const char *name, *about;
        } solids[] = {{"cube", "a box"},           {"sphere", "a ball"},        {"cylinder", "a cylinder, standing up"},
                      {"cone", "a cone, point up"}, {"torus", "a ring, lying flat"}, {"plane", "a flat square, facing up"}};
        for (const auto &solid : solids)
            kinds << K{solid.name, K::Mesh, solid.about, "", {size, at}};
        kinds << QVector<RecipeNodeKind>{
            {"lathe", K::Mesh, "a profile turned round the Y axis", "",
             {{"profile", T::Points2, nullptr, "[[radius, height], ...] from one end to the other"},
              {"segments", T::Number, "32", "how many sides it has"},
              {"degrees", T::Number, "360", "how far round it goes"}}},
            {"extrude", K::Mesh, "a flat outline made thick along Z", "",
             {{"outline", T::Points2, nullptr, "[[x, y], ...] round the edge"},
              {"depth", T::Number, nullptr, "how thick"}}},
            {"sweep", K::Mesh, "a pipe or a rail along a path", "index total t",
             {{"along", T::Places, nullptr, "the path"},
              {"radius", T::Number, "0.05", "of a round section"},
              {"sides", T::Number, "12", "corners of a round section"},
              {"profile", T::Points2, "", "a section of its own instead, [[x, y], ...]"},
              {"twist", T::Number, "0", "degrees it turns from end to end"},
              {"size", T::Each, "1", "the section's size at each point of the path"}}},

            {"places", K::Places, "so many places, each worked out by formula", "index total t",
             {{"count", T::Number, nullptr, "how many"},
              {"at", T::EachVector, nullptr, "where each is"},
              {"turn", T::EachVector, "[0, 0, 0]", "how each is turned, in degrees"},
              {"size", T::EachSize, "1", "how large each is"},
              {"closed", T::Flag, "false", "whether, as a path, the last goes on to the first"}}},
            {"grid", K::Places, "places in rows", "",
             {{"count", T::Vector, nullptr, "how many along X, Y and Z"},
              {"step", T::Vector, nullptr, "how far apart along each"},
              {"centered", T::Flag, "true", "whether its middle is at 0, or its first place"}}},
            {"circle", K::Places, "places round the Y axis, each turned to face out", "",
             {{"count", T::Number, nullptr, "how many"},
              {"radius", T::Number, "1", "how far out"},
              {"degrees", T::Number, "360", "how far round they go"},
              {"from", T::Number, "0", "where the first is, in degrees from +Z toward +X"}}},
            {"path", K::Places, "a path through points, smooth or with corners", "",
             {{"points", T::Points3, nullptr, "[[x, y, z], ...]"},
              {"smooth", T::Flag, "true", "whether it bends smoothly through them"},
              {"steps", T::Number, "12", "pieces to each bend"},
              {"closed", T::Flag, "false", "whether it goes back to its start"}}},
            {"spread", K::Places, "places evenly along a path, each turned to face along it", "",
             {{"along", T::Places, nullptr, "the path"},
              {"count", T::Number, "", "how many, the ends included"},
              {"every", T::Number, "", "or how far apart, at most"},
              {"upright", T::Flag, "true", "whether they stand straight up on a path that climbs"}}},
            {"scatter", K::Places, "places at random over a surface, each turned to stand on it", "x y z nx ny nz",
             {{"on", T::Mesh, nullptr, "the surface"},
              {"count", T::Number, nullptr, "how many, fewer if they don't fit"},
              {"seed", T::Number, "0", "another number gives another arrangement"},
              {"apart", T::Number, "0", "how near two may be"},
              {"where", T::Each, "1", "leaves out the places where this is 0"},
              {"upright", T::Flag, "false", "whether they stand straight up instead"}}},
            {"corners", K::Places, "a place at each point of a mesh", "", {{"of", T::Mesh, nullptr, "the mesh"}}},
            {"middles", K::Places, "a place in the middle of each face, turned to stand on it", "", {{"of", T::Mesh, nullptr, "the mesh"}}},

            {"copy", K::Mesh, "shapes put at places", eachPlace,
             {{"of", T::Meshes, nullptr, "the shape, or a list to pick from"},
              {"on", T::Places, nullptr, "the places"},
              {"pick", T::Each, "\"index\"", "which of the list, from 0, going round"},
              {"move", T::EachVector, "[0, 0, 0]", "moves each, as it is turned"},
              {"turn", T::EachVector, "[0, 0, 0]", "turns each, besides its place's own turn"},
              {"size", T::EachSize, "1", "makes each larger or smaller; 0 leaves it out"},
              {"upright", T::Flag, "false", "leaves out the place's own turn"}}},
            {"join", K::Mesh, "several shapes as one, each surface left as it is", "", {{"of", T::Meshes, nullptr, "the shapes"}}},
            {"paint", K::Mesh, "a shape made of one of the recipe's materials", eachFace,
             {{"of", T::Mesh, nullptr, "the shape"},
              {"material", T::Material, nullptr, "which, by its name in \"materials\""},
              {"where", T::Each, "1", "which faces"}, inside, near, within}},
            {"boolean", K::Mesh, "solids cut from, joined into or kept within one another", "",
             {{"of", T::Mesh, nullptr, "the solid"},
              {"with", T::Meshes, nullptr, "what is taken from it"},
              {"how", T::Word, "\"difference\"", "what is done", "difference union intersection"}}},
            {"move", K::Same, "all of it moved, turned and sized together", "",
             {{"of", T::Either, nullptr, "a mesh or places"},
              {"by", T::Vector, "[0, 0, 0]", "how far"},
              {"turn", T::Vector, "[0, 0, 0]", "in degrees"},
              {"size", T::Size, "1", "how much larger, first of the three"}}},
            {"parts", K::Mesh, "each separate part of a shape moved, turned and sized by itself: a text's letters, planks, shards", eachPlace,
             {{"of", T::Mesh, nullptr, "the shape"},
              {"by", T::Word, "\"letters\"", "what is a part: of what is no text, each loose piece", "letters words lines pieces"},
              {"move", T::EachVector, "[0, 0, 0]", "how far each goes"},
              {"turn", T::EachVector, "[0, 0, 0]", "turns each where it is, in degrees"},
              {"size", T::EachSize, "1", "makes each larger or smaller; 0 leaves it out"},
              {"about", T::Word, "\"middle\"", "what of it stays in place as it turns and grows", "middle bottom"}}},
            {"shift", K::Same, "each point moved by a formula: waves, bends, tapers", eachPoint,
             {{"of", T::Either, nullptr, "a mesh or places"}, {"by", T::EachVector, nullptr, "how far each goes"}}},
            {"keep", K::Same, "only the faces or places where a formula isn't 0", eachFace,
             {{"of", T::Either, nullptr, "a mesh or places"}, {"where", T::Each, nullptr, "what stays"}, inside, near, within}},
            {"divide", K::Mesh, "faces with four corners cut into rows and columns, for panels, tiles, keys or windows to raise", eachFace,
             {{"of", T::Mesh, nullptr, "the mesh"},
              {"across", T::Number, "1", "how many across"},
              {"up", T::Number, "1", "how many up, or along Z on what lies flat"},
              {"size", T::Number, "", "instead: about how large each piece is"},
              {"where", T::Each, "1", "which faces"}, inside, near, within}},
            {"mirror", K::Mesh, "a mesh and its reflection", "",
             {{"of", T::Mesh, nullptr, "the mesh"}, {"axis", T::Word, "\"x\"", "across which axis", "x y z"}}},
            {"raise", K::Mesh, "faces inset, then lifted out or pushed in, each on its own: panels, tiles, keys, windows", eachFace,
             {{"of", T::Mesh, nullptr, "the mesh"},
              {"where", T::Each, "1", "which faces"},
              {"inset", T::Number, "0", "how far each is drawn in from its edge"},
              {"amount", T::Number, "0", "how far out, or in when below 0"},
              {"straight", T::Number, "0", "1 leaves the border flat and the sides upright; 0 slopes from the edge to the middle, as a key does"},
              {"material", T::Material, "", "what the raised faces are then made of, by its name in \"materials\""}, inside, near, within}},
            {"bevel", K::Mesh, "sharp edges cut back", "",
             {{"of", T::Mesh, nullptr, "the mesh"},
              {"width", T::Number, nullptr, "how far from the edge"},
              {"segments", T::Number, "1", "1 for flat, more for round"},
              {"angle", T::Number, "30", "edges sharper than this, in degrees"}}},
            {"subdivide", K::Mesh, "a mesh smoothed", "",
             {{"of", T::Mesh, nullptr, "the mesh"}, {"levels", T::Number, "1", "1 to 4"}}},
            {"choose", K::Same, "one thing or another", "",
             {{"when", T::Number, nullptr, "anything but 0 for \"of\", 0 for \"else\""},
              {"of", T::Either, nullptr, "a mesh or places"},
              {"else", T::Either, "", "the same sort; nothing at all when left out"}}},
        };
        return kinds;
    }();
    return all;
}

const RecipeNodeKind *recipeNodeKind(const QString &name) {
    for (const RecipeNodeKind &kind : recipeNodes())
        if (name == QLatin1String(kind.name))
            return &kind;
    return nullptr;
}
