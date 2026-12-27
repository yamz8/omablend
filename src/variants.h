#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include "scenemerge.h"

// Variants of a scene: copies to try something on, by several agents at once
// if need be, while the scene itself stays as it is. A person looks at them
// side by side and takes one, or some of its objects, back into the scene.
//
// Each is a scene file of its own, so every command works on it as on any
// other, in a folder beside the scene:
//
//   lamp.omablend
//   lamp.variants/
//     tall.omablend            the variant
//     .begun/tall.omablend     the scene as it was when the variant was made
//     .begun/tall.json         {"note": "...", "made": "2026-12-24T10:00:00Z"}
//     .taken/tall.omablend     the variant as it was when last taken from
//
// The two it is compared with are what lets a variant be taken into a scene
// that was worked on meanwhile: see scenemerge.h.

struct Variant {
    QString name, path;
    QString note;
    QString made; // ISO 8601, UTC.
};

QString variantsFolder(const QString &scenePath);
// The files kept for comparison, beside the variant itself.
QStringList variantHistory(const QString &scenePath, const QString &name);
// Why it can't name one, or empty.
QString variantNameProblem(const QString &name);
// By when they were made, the first first.
QVector<Variant> variantsOf(const QString &scenePath);
// The scene a variant's file belongs to, or empty for any other file.
QString sceneOfVariant(const QString &path);

// Makes one of `from`, which is the scene as it is, unsaved work and all, or
// another variant of it. False with *error set.
bool makeVariant(const QString &scenePath, const Backend &scene, const Backend &from, const QString &name, const QString &note,
                 Variant *made, QString *error);
// Puts its files in the desktop's trash, or, where there is none, removes them.
bool dropVariant(const QString &scenePath, const QString &name, QString *error);

// A variant with what it is compared with.
struct OpenVariant {
    Variant variant;
    SceneState now, begun, taken;
    bool wasTaken = false;
};
// May be called on any thread.
bool openVariant(const QString &scenePath, const QString &name, OpenVariant *variant, QString *error);

struct TakeOptions {
    // Objects of the variant, or removed by it, by reference; all if empty.
    QJsonArray only;
    // What to do where both changed one thing: "" refuses, "scene" keeps the
    // scene's, "variant" takes the variant's.
    QString prefer;
};
// Takes the variant into `scene`, a copy to be used only if this is true.
// *result has "changes" (diffShort()), "conflicts" [{"id", "name", "field"}]
// and, when refused, "error". A rule that must hold is never broken by it.
bool takeVariant(const OpenVariant &variant, Backend *scene, const TakeOptions &options, QJsonObject *result);
// Puts in *result what else a merge has to say: "ungrounded" [{"id", "name"}], of which
// it is no longer known what they did before `ground`, and "said", that in words.
void tellUngrounded(const MergeResult &merged, QJsonObject *result);
// The same into the scene of a window, as one step there, saved when nothing
// in it was unsaved: *result then has "saved" too.
bool takeInWindow(const OpenVariant &variant, Backend *window, const TakeOptions &options, QJsonObject *result);
// Once a take is made: the variant is remembered as it was taken.
void rememberTaken(const OpenVariant &variant);
// Brings the scene's own changes since into the variant, which then begins
// at the scene as it now is. Saves the variant, whose lock (scenelock.h) the
// caller holds.
bool updateVariant(const OpenVariant &variant, const Backend &scene, const QString &prefer, QJsonObject *result);
