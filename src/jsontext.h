#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QJsonObject>

// A long text kept as a string in a small JSON object: the scene in a recovery
// copy, or in a window's answer. Through QJsonObject it is held several times
// over, twice of them with two bytes to a letter, so it is written and read
// here where it lies.

// The object in one line, as QJsonDocument writes it, in two parts with the
// string at key, which is "" in the object, to be written between them.
struct AroundText {
    AroundText(const QJsonObject &object, const char *key);
    QByteArray before, after;
};

// Text as it stands inside a JSON string.
QByteArray quotedText(QByteArrayView text);

// Takes the string at key out of an object's JSON, leaving "" there, and gives
// its text. False, with nothing changed, when there is none or it is broken.
bool takeText(QByteArray *json, const char *key, QByteArray *text);
