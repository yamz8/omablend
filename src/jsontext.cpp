#include "jsontext.h"

#include <QJsonArray>
#include <QJsonDocument>

namespace {
// How the key and the start of its string are written. Every quote inside a
// string has a backslash before it, so this is never found in one.
QByteArray opening(const char *key) { return QByteArray("\"") + key + "\":\""; }
} // namespace

AroundText::AroundText(const QJsonObject &object, const char *key) {
    const QByteArray whole = QJsonDocument(object).toJson(QJsonDocument::Compact), start = opening(key);
    const qsizetype at = whole.indexOf(start + '"') + start.size();
    before = whole.first(at);
    after = whole.sliced(at);
}

QByteArray quotedText(QByteArrayView text) {
    QByteArray quoted;
    quoted.reserve(text.size() + text.size() / 8);
    const char *from = text.begin();
    for (const char *at = from; at != text.end(); ++at) {
        const char letter = *at;
        if (letter != '"' && letter != '\\' && uchar(letter) >= 0x20)
            continue;
        quoted += QByteArrayView(from, at);
        from = at + 1;
        switch (letter) {
        case '"': quoted += "\\\""; break;
        case '\\': quoted += "\\\\"; break;
        case '\b': quoted += "\\b"; break;
        case '\f': quoted += "\\f"; break;
        case '\n': quoted += "\\n"; break;
        case '\r': quoted += "\\r"; break;
        case '\t': quoted += "\\t"; break;
        default: quoted += "\\u00" + QByteArray(1, letter).toHex();
        }
    }
    return quoted += QByteArrayView(from, text.end());
}

bool takeText(QByteArray *json, const char *key, QByteArray *text) {
    const QByteArray start = opening(key);
    const qsizetype found = json->indexOf(start);
    if (found < 0)
        return false;
    const char *const begin = json->constData() + found + start.size(), *const end = json->constData() + json->size();
    QByteArray read;
    read.reserve(end - begin);
    const char *from = begin, *at = begin;
    for (; at < end && *at != '"'; ++at) {
        // A string holds no line break or other control letter as it is.
        if (uchar(*at) < 0x20)
            return false;
        if (*at != '\\')
            continue;
        read += QByteArrayView(from, at);
        if (++at == end)
            return false;
        switch (*at) {
        case '"': read += '"'; break;
        case '\\': read += '\\'; break;
        case '/': read += '/'; break;
        case 'b': read += '\b'; break;
        case 'f': read += '\f'; break;
        case 'n': read += '\n'; break;
        case 'r': read += '\r'; break;
        case 't': read += '\t'; break;
        case 'u': {
            // A letter by its number, or two for one past the first 65536.
            // Qt reads them, as many as stand together.
            const char *run = at - 1;
            while (end - run >= 6 && run[0] == '\\' && run[1] == 'u')
                run += 6;
            if (run == at - 1)
                return false; // Cut short.
            const QJsonDocument letters = QJsonDocument::fromJson("[\"" + QByteArray(at - 1, run - (at - 1)) + "\"]");
            if (!letters.isArray())
                return false;
            read += letters.array().at(0).toString().toUtf8();
            at = run - 1;
            break;
        }
        default: return false;
        }
        from = at + 1;
    }
    if (at >= end)
        return false;
    read += QByteArrayView(from, at);
    *text = read;
    json->remove(begin - json->constData(), at - begin);
    return true;
}
