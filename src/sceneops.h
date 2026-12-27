#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>

class Backend;
struct SceneObject;

// The operations `omablend edit` applies (see agentcommands.h), as a
// library function so they are tested without a process. A batch is a JSON
// array of objects, each {"op": name, ...fields}; opsReference() says what
// every operation takes.
//
// applyOps() first checks the whole batch's shape (operation names, field
// names, types and ranges) and then applies it, one operation after
// another, to the scene in the Backend. It returns true with one result per
// operation in *results, each {"op": name, "objects": [{"index", "name"}]},
// the objects as the scene stands after the whole batch (an index of null
// for one removed later in the batch). On the first operation that can't be
// done it stops and returns false with *failedAt the operation's place in
// the batch, counted from 0 (an entry that isn't an operation object at all
// counts as that operation failing), and *error a sentence that
// names the operation, says why, and says what would be accepted. The
// Backend may then hold the operations before it applied; the caller throws
// it away, which is how the command writes all or nothing.
//
// A value with no "frame" goes in as given: the rest pose, exactly as the
// file stores it, even under a parent whose keys move it. With "frame" it
// is a key there, taken as what the object shows at that frame, as an edit
// in the window is. A channel that has keys takes a value only with
// "frame" or "rest": true (which sets the value under the keys); "frame" on
// a channel with no keys is refused, as only the "key" operation starts
// animation. lookAt and restOn measure other objects as shown at the
// operation's frame, or the first.
//
// Operations that take long (simulate, drape and cloth) tell `work` how far
// they are, if it is given, and stop when it says so; and where the window can bring
// about what they refuse, it gets to know why in other than words.
struct OpsWork {
    // From 0 to 1; false stops it, which fails as a refusal does.
    std::function<bool(double)> going;
    // {"kind": "carried", "names": ["Ball", "Cart"]}, or empty.
    QJsonObject trouble;
};
bool applyOps(Backend &backend, const QJsonArray &ops, QJsonArray *results, QString *error, int *failedAt, OpsWork *work = nullptr);

// A sentence for each object whose modifiers were stopped by the limits in
// modifiers.h, which would otherwise look like an edit that did nothing.
QStringList cutShort(const QVector<SceneObject> &objects);

// Every operation with its fields, one line each: what `edit --help` shows.
QString opsSummary();
// Every operation in a line of what it does, to choose from: what
// `edit --ops-help` prints.
QString opsReference();
// These operations, by name, with every field's type, range and default, and an
// example of each. "notes" is what goes for several, the values of keys, and
// textures; "all" is all of it. Empty with *error set when there is no such.
QString opsReference(const QStringList &parts, QString *error);
QString opsNotes();
