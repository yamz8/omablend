#pragma once

#include <QSet>
#include <QString>
#include <QVector>
#include <functional>

struct SceneObject;

// Booleans that stay editable, and recipes made with other objects. A Boolean
// modifier (see modifiers.h) names another object, and a recipe may, and what it makes depends on that object's shape and place,
// while evaluatedMesh() is given one object alone. So a list of objects is
// settled: each object with such modifiers is handed the shapes they name, as
// they are and where they are (SceneObject::pieces), and each object named is
// marked as one that shapes another (SceneObject::tool). Neither is part of
// an object's content. The Backend settles its list after every change, and
// whatever reads, merges or poses a list of its own settles that.
//
// A tool isn't drawn, rendered or exported as a surface of its own, unless a
// modifier that names it says `keep`: the hole is what is to be seen, not
// what made it. The window draws its outline, to take hold of it by. What a
// recipe is made with is drawn as ever: ground that stones lie on is ground.

// Whether any object has a modifier that names another.
bool hasCuts(const QVector<SceneObject> &objects);

// Settles the list, and says in which rows anything came of it. rowOf finds
// an object by its lasting id, -1 for none; without one the list is looked
// through. It leaves out the modifiers the scene has no room for, too (see
// sceneroom.h): for a scene as it is at a frame, those that are left
// out of the scene at rest stay so, and in the midst of many changes none are
// asked about.
enum class RoomFor { Scene, Frame, Unasked };
QVector<int> settleCuts(QVector<SceneObject> *objects, const std::function<int(const QString &)> &rowOf = {}, RoomFor asked = RoomFor::Scene);

// Whether `object` naming `with` would have a shape depend on itself, by way
// of any number of others. Both are lasting ids.
bool cutsLeadBack(const QVector<SceneObject> &objects, const QString &object, const QString &with);

// Takes out the Boolean modifiers that name an object that isn't there, a
// light or a camera, or one that leads back to the object itself, and has a
// recipe, or a skin, no longer name one; the rows it changed.
QVector<int> dropLostCuts(QVector<SceneObject> *objects);

// The lasting ids of what an object's modifiers name, each once.
QVector<QString> cutBy(const SceneObject &object);

// The rows whose shape may change with the frame: by bones or shapes, or by what cuts them.
// animated is as animatedRows() has it.
QVector<bool> reshapedRows(const QVector<SceneObject> &objects, const QVector<bool> &animated);
