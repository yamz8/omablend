#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <optional>

#include "match.h"

struct SceneObject;

namespace Match {

// A picture and where it is seen from: one of the scene's cameras, or a side,
// for a drawing with no perspective. The scene's cameras all have perspective,
// so such a view is only of the match, and is not in the scene.
struct Sight {
    QString file, from;
    Picture picture;

    // Of a side: the way it looks from the scene to the eye, what is in the
    // picture's middle, and how many scene units it is high.
    std::optional<QVector3D> side;
    std::optional<QVector3D> middle;
    double height = 0;

    // "Camera", "right", "right height=2 at=0,0.75,0" or "from=1,0.5,1 height=2".
    // Reads the picture. False with *error a sentence.
    bool take(const QString &path, const QString &where, QString *error);
    // The row of the camera it names. False with *error a sentence.
    bool camera(const QVector<SceneObject> &objects, int *row, QString *error) const;
    // What isn't given of a side is what lays the scene's outline on the
    // picture's, for a picture that shows one.
    bool resolve(const QVector<SceneObject> &objects, const Scene &scene, View *view, QString *error) const;
    // A plain rim all round a picture is taken for nothing. Where the scene has
    // something there, a floor or a wall, it is that instead.
    void fillWhenCovered(const Scene &scene, const View &view);
};

QString viewHelp();
QVector<Named> named(const QVector<SceneObject> &objects);
// What is seen of a scene but has no edges to go by, and so isn't compared:
// "the particles of Fountain", "the hair of Bear".
QStringList leftOut(const QVector<SceneObject> &objects);

} // namespace Match
