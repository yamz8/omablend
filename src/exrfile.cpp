#include "exrfile.h"

#include <QFile>
#include <QSaveFile>
#include <QtEndian>
#include <algorithm>
#include <cstring>
#include <qfloat16.h>

namespace ExrFile {
namespace {

constexpr quint32 magic = 20000630;
constexpr int stripRows = 16; // As many rows as zlib's strips have.
constexpr int longestSide = 65536;
// A render of ours has 18 at most, at 4096 a side.
constexpr int mostChannels = 20;
enum Squeeze { None = 0, ZipRows = 2, Zip = 3 };
enum Kind { Whole = 0, Half = 1, Float = 2 };

// Numbers in the file's order, the smallest byte first.
template <typename T>
void put(QByteArray *out, T value) {
    char bytes[sizeof(T)];
    qToLittleEndian(value, bytes);
    out->append(bytes, sizeof(T));
}
void putText(QByteArray *out, const QByteArray &text) { out->append(text).append('\0'); }
void putAttribute(QByteArray *out, const QByteArray &name, const QByteArray &type, const QByteArray &value) {
    putText(out, name);
    putText(out, type);
    put(out, qint32(value.size()));
    out->append(value);
}

// What zlib is given: the strip's bytes, every other one first and the rest
// after, each as how far it is from the one before. Numbers near one another
// then become long runs of the same byte.
QByteArray combed(const QByteArray &plain) {
    const qsizetype size = plain.size(), half = (size + 1) / 2;
    QByteArray out(size, Qt::Uninitialized);
    const char *from = plain.constData();
    char *to = out.data();
    for (qsizetype i = 0; i < size; ++i)
        to[(i & 1 ? half : 0) + i / 2] = from[i];
    uchar last = size ? uchar(to[0]) : 0;
    for (qsizetype i = 1; i < size; ++i) {
        const uchar now = uchar(to[i]);
        to[i] = char(uchar(now - last + 128));
        last = now;
    }
    return out;
}
QByteArray uncombed(QByteArray bytes) {
    const qsizetype size = bytes.size(), half = (size + 1) / 2;
    char *from = bytes.data();
    for (qsizetype i = 1; i < size; ++i)
        from[i] = char(uchar(uchar(from[i - 1]) + uchar(from[i]) - 128));
    QByteArray out(size, Qt::Uninitialized);
    char *to = out.data();
    for (qsizetype i = 0; i < size; ++i)
        to[i] = from[(i & 1 ? half : 0) + i / 2];
    return out;
}

// Takes a file apart from the front, and says when it runs out.
struct Reader {
    const QByteArray &bytes;
    qsizetype at = 0;
    bool ok = true;
    template <typename T>
    T take() {
        if (!ok || bytes.size() - at < qsizetype(sizeof(T))) {
            ok = false;
            return {};
        }
        const T value = qFromLittleEndian<T>(bytes.constData() + at);
        at += qsizetype(sizeof(T));
        return value;
    }
    QByteArray text() {
        const qsizetype end = ok ? bytes.indexOf('\0', at) : -1;
        if (end < 0) {
            ok = false;
            return {};
        }
        const QByteArray value = bytes.mid(at, end - at);
        at = end + 1;
        return value;
    }
    QByteArray block(qsizetype size) {
        if (!ok || size < 0 || bytes.size() - at < size) {
            ok = false;
            return {};
        }
        at += size;
        return bytes.mid(at - size, size);
    }
};

quint16 halfBits(float value) {
    const qfloat16 half(value);
    quint16 bits;
    std::memcpy(&bits, &half, sizeof bits);
    return bits;
}
float fromHalf(quint16 bits) {
    qfloat16 half;
    std::memcpy(static_cast<void *>(&half), &bits, sizeof bits);
    return float(half);
}

qsizetype bytesOf(int kind) { return kind == Half ? 2 : 4; }

} // namespace

const QVector<float> *Image::channel(const QByteArray &name) const {
    for (const Channel &channel : channels)
        if (channel.name == name)
            return &channel.values;
    return nullptr;
}

QByteArray toBytes(const Image &image) {
    const int w = image.size.width(), h = image.size.height();
    // The format wants them by name.
    QVector<const Channel *> channels;
    for (const Channel &channel : image.channels)
        channels << &channel;
    std::sort(channels.begin(), channels.end(), [](const Channel *a, const Channel *b) { return a->name < b->name; });

    QByteArray out;
    put(&out, magic);
    put(&out, quint32(2));
    QByteArray list;
    for (const Channel *channel : channels) {
        putText(&list, channel->name);
        put(&list, qint32(channel->half ? Half : Float));
        put(&list, quint32(0));
        put(&list, qint32(1));
        put(&list, qint32(1));
    }
    list.append('\0');
    putAttribute(&out, "channels", "chlist", list);
    putAttribute(&out, "compression", "compression", QByteArray(1, char(Zip)));
    QByteArray window;
    for (const int edge : {0, 0, w - 1, h - 1})
        put(&window, qint32(edge));
    putAttribute(&out, "dataWindow", "box2i", window);
    putAttribute(&out, "displayWindow", "box2i", window);
    putAttribute(&out, "lineOrder", "lineOrder", QByteArray(1, '\0'));
    QByteArray one, middle;
    put(&one, 1.0f);
    put(&middle, 0.0f);
    put(&middle, 0.0f);
    putAttribute(&out, "pixelAspectRatio", "float", one);
    putAttribute(&out, "screenWindowCenter", "v2f", middle);
    putAttribute(&out, "screenWindowWidth", "float", one);
    for (auto text = image.texts.cbegin(); text != image.texts.cend(); ++text)
        putAttribute(&out, text.key(), "string", text.value());
    out.append('\0');

    // Where each strip starts, filled in as they are made.
    const int strips = (h + stripRows - 1) / stripRows;
    qsizetype table = out.size();
    out.append(qsizetype(strips) * 8, '\0');
    qsizetype rowBytes = 0;
    for (const Channel *channel : channels)
        rowBytes += bytesOf(channel->half ? Half : Float) * w;
    for (int strip = 0; strip < strips; ++strip) {
        const int first = strip * stripRows, last = std::min(h, first + stripRows);
        QByteArray plain(rowBytes * (last - first), Qt::Uninitialized);
        char *to = plain.data();
        for (int y = first; y < last; ++y)
            for (const Channel *channel : channels) {
                const float *row = channel->values.constData() + qsizetype(y) * w;
                if (channel->half)
                    for (int x = 0; x < w; ++x, to += 2)
                        qToLittleEndian(halfBits(row[x]), to);
                else
                    for (int x = 0; x < w; ++x, to += 4)
                        qToLittleEndian(row[x], to);
            }
        // Qt puts the length in front of what zlib gives. A strip zlib only
        // makes longer is kept as it is, which is how a reader knows it.
        const QByteArray squeezed = qCompress(combed(plain), 4).mid(4);
        const QByteArray &kept = squeezed.size() < plain.size() ? squeezed : plain;
        qToLittleEndian(quint64(out.size()), out.data() + table);
        table += 8;
        put(&out, qint32(first));
        put(&out, qint32(kept.size()));
        out.append(kept);
    }
    return out;
}

bool fromBytes(const QByteArray &bytes, Image *image, QString *error) {
    const auto fail = [&](const QString &why) {
        *error = why;
        return false;
    };
    const QString broken = "The file is cut short or damaged.";
    Reader in{bytes};
    if (in.take<quint32>() != magic || !in.ok)
        return fail("It isn't an OpenEXR image.");
    const quint32 version = in.take<quint32>();
    if ((version & 0xff) != 2 || version & 0x1a00)
        return fail("It is a tiled, deep or many-part OpenEXR image; only a flat one can be read.");

    QVector<int> kinds;
    Image made;
    int squeeze = -1, box[4] = {0, 0, -1, -1};
    for (QByteArray name; !(name = in.text()).isEmpty();) {
        const QByteArray type = in.text(), value = in.block(in.take<qint32>());
        if (!in.ok)
            return fail(broken);
        Reader inner{value};
        if (name == "channels") {
            for (QByteArray channel; !(channel = inner.text()).isEmpty();) {
                const int kind = inner.take<qint32>();
                inner.take<quint32>();
                const int across = inner.take<qint32>(), down = inner.take<qint32>();
                if (!inner.ok || kind < Whole || kind > Float)
                    return fail(broken);
                if (across != 1 || down != 1)
                    return fail("It has channels of different sizes, which can't be read.");
                kinds << kind;
                made.channels << Channel{channel, kind == Half, {}};
            }
        } else if (name == "compression") {
            squeeze = inner.take<quint8>();
        } else if (name == "dataWindow") {
            for (int &edge : box)
                edge = inner.take<qint32>();
        } else if (type == "string") {
            made.texts.insert(name, value);
        }
        if (!inner.ok)
            return fail(broken);
    }
    const qint64 w = qint64(box[2]) - box[0] + 1, h = qint64(box[3]) - box[1] + 1;
    if (!in.ok || w < 1 || h < 1 || w > longestSide || h > longestSide || made.channels.isEmpty())
        return fail(broken);
    if (squeeze != None && squeeze != ZipRows && squeeze != Zip)
        return fail("It is squeezed in a way that can't be read here; save it with ZIP or none.");
    made.size = QSize(int(w), int(h));
    qsizetype rowBytes = 0;
    for (const int kind : kinds)
        rowBytes += bytesOf(kind) * w;
    const int rows = squeeze == Zip ? stripRows : 1;
    const qint64 strips = (h + rows - 1) / rows;
    // Each strip has eight bytes in the table and eight of its own at least,
    // so a small file can't ask for a great deal of memory by its size alone.
    if (bytes.size() - in.at < strips * 16 || rowBytes * h / 1100 > bytes.size())
        return fail(broken);
    // Nor can one whose strips aren't there, or too short for what they are to
    // hold, however much its size and its channels say. zlib makes a thousandth
    // of what it is given at best.
    if (w * h * made.channels.size() > 4096LL * 4096 * mostChannels)
        return fail(QString("It is %1 x %2 pixels with %3 channels, more than can be read: 4096 x 4096 with %4 is the most. Save it smaller or with fewer.")
                        .arg(w).arg(h).arg(made.channels.size()).arg(mostChannels));
    in.block(strips * 8);
    Reader ahead = in;
    for (qint64 strip = 0; strip < strips; ++strip) {
        const qint64 first = qint64(ahead.take<qint32>()) - box[1];
        const qint64 kept = ahead.block(ahead.take<qint32>()).size();
        if (!ahead.ok || first < 0 || first >= h || kept < rowBytes * std::min<qint64>(rows, h - first) / 1100)
            return fail(broken);
    }
    for (Channel &channel : made.channels)
        channel.values.resize(w * h);
    QVector<bool> had(strips);
    for (qint64 strip = 0; strip < strips; ++strip) {
        const qint64 first = qint64(in.take<qint32>()) - box[1];
        const QByteArray kept = in.block(in.take<qint32>());
        if (!in.ok || first < 0 || first >= h || first % rows || had[first / rows])
            return fail(broken);
        had[first / rows] = true;
        const qint64 count = std::min<qint64>(rows, h - first);
        const qsizetype size = rowBytes * count;
        QByteArray plain = kept;
        if (kept.size() < size && squeeze != None) {
            QByteArray sized(4, Qt::Uninitialized);
            qToBigEndian(quint32(size), sized.data());
            plain = uncombed(qUncompress(sized + kept));
        }
        if (plain.size() != size)
            return fail(broken);
        const char *from = plain.constData();
        for (qint64 y = first; y < first + count; ++y)
            for (qsizetype c = 0; c < kinds.size(); ++c) {
                float *row = made.channels[c].values.data() + y * w;
                for (qint64 x = 0; x < w; ++x, from += bytesOf(kinds[c])) {
                    if (kinds[c] == Half)
                        row[x] = fromHalf(qFromLittleEndian<quint16>(from));
                    else if (kinds[c] == Float)
                        row[x] = qFromLittleEndian<float>(from);
                    else
                        row[x] = float(qFromLittleEndian<quint32>(from));
                }
            }
    }
    *image = std::move(made);
    return true;
}

bool write(const QString &path, const Image &image, QString *error) {
    const QByteArray bytes = toBytes(image);
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit())
        return true;
    *error = file.errorString();
    return false;
}

bool read(const QString &path, Image *image, QString *error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        *error = file.errorString();
        return false;
    }
    return fromBytes(file.readAll(), image, error);
}

} // namespace ExrFile
