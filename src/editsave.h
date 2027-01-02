#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <functional>

class Backend;

// A batch of operations done to a scene and saved, for the commands that change
// one: `edit`, and `match --fit`. While a window has the scene open it is done
// there, as one step the person can undo; otherwise to the file, which no other
// Omablend can write meanwhile, and which is read again if one did.
struct EditJob {
    QString path;   // The scene that `backend` was opened from.
    QString out;    // Where to save it, when not over itself.
    bool fresh = false; // `backend` is a new scene, and no file may be there.
    bool replace = false; // With fresh: one that is there is written over, unless a window has it open.
    bool write = true;
    bool inWindow = false; // What openAsShown() said.

    // How long to wait for a window that is busy: a drag, a dialog. More for
    // what took long to work out, and until givenUp, if given, is true.
    int waitMilliseconds = 30000;
    std::function<bool()> givenUp;

    // Set as it goes.
    bool inPlace = false;
    QString target;

    // Called with the scene as it is just before the operations.
    std::function<void(const Backend &)> before;
};
// What is said when a new scene is asked for where there is one.
QString existsAlready(const QString &path);
// False with *error a sentence and *extra what else to say as JSON. The result
// is applyOps()'s with what changed; it has "saved" when a window did it, and
// `backend` then still holds the scene as it was.
bool editAndSave(Backend &backend, EditJob &job, const QJsonArray &ops, QJsonObject *result, QString *error, QJsonObject *extra);
