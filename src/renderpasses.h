#pragma once

#include <QColor>
#include <QJsonObject>
#include <QRect>
#include <QSize>
#include <QString>
#include <QVector>

#include "exrfile.h"

// What a traced render knows of each pixel beside its colour, for another
// tool to change the picture by (a haze by depth, one object's colour) and
// for an agent to know what it is looking at.
//
// They go in one OpenEXR file beside the picture, shot.exr for shot.png, the
// same size, with these channels:
//
//   R G B A             the light itself, cleaned of grain, before the
//                       picture eases its brightest toward white; A is how
//                       much of the pixel is covered, and is multiplied in
//   albedo.R .G .B      the surface's own colour, with no light on it
//   normal.X .Y .Z      the way the surface faces, in the scene's axes
//   depth.Z             how far ahead of the camera, along the way it points
//                       and not along the ray: a wall square to it is one
//                       depth all over. 1e10 where there is nothing
//   position.X .Y .Z    the point of the scene seen
//   objectId.X          the object, 1 for the scene's first; 0 for nothing
//   materialId.X        the material, numbered from 1; objects that share
//                       one have the same number
//
// The first three are blended at an object's edge as the picture is. The
// rest can't be, as halfway between two objects there is no third: they are
// what is under the middle of the pixel, seen with no lens blur. Glass is
// what is seen where there is glass, not what is behind it.
//
// Who the numbers are is in the file too, as JSON in the text attribute
// "omablend": {"objects": [...], "materials": [...]}, as toJson() has it.
struct RenderPasses {
    static constexpr float nothing = 1e10f; // The depth where nothing is.

    struct SeenObject {
        int number = 0; // In the pass; its place in the scene's list is one less.
        int material = 0; // The first of its materials that is seen.
        QString name, key;
        qint64 pixels = 0;
        QRect box; // Of its pixels, from the picture's top left.
    };
    struct SeenMaterial {
        int number = 0;
        QString key;
        QColor color;
        QVector<int> objects; // The numbers of those seen in it.
        QString name;         // What an object of several materials calls it.
    };

    QSize size;
    // Rows from the top left, as many numbers per pixel as they have channels.
    QVector<float> light, albedo, normal, position, depth;
    QVector<int> object, material;
    // Only what the picture shows, by number.
    QVector<SeenObject> objects;
    QVector<SeenMaterial> materials;

    bool isEmpty() const { return size.isEmpty(); }
    // Counts the pixels of each of objects, and drops those with none and
    // the materials nothing seen has.
    void count();
    QJsonObject toJson() const;

    ExrFile::Image toImage() const;
    // False with *error a sentence for an image that isn't one of these.
    static bool fromImage(const ExrFile::Image &image, RenderPasses *passes, QString *error);
    // shot.exr for shot.png or shot.mp4.
    static QString pathBeside(const QString &picture);
};
