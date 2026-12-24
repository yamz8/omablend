#pragma once

#include <QByteArray>
#include <QMap>
#include <QSize>
#include <QString>
#include <QVector>

// Images of any number of channels in one OpenEXR file (openexr.com), the
// form other 3D and compositing tools read render passes in: plain numbers
// rather than colours of 0 to 255, so a depth of 12.5 is 12.5.
//
// Written here rather than with OpenEXR's own library, as a flat image in
// strips of 16 rows squeezed by zlib is a small part of the format and needs
// nothing Qt doesn't have. read() takes back what write() makes, and any
// other single flat image without squeezing or with zlib's; tiled, layered
// and deep files, and those squeezed in other ways, it refuses by name.
namespace ExrFile {

struct Channel {
    // "R", or a layer and a channel: "normal.X". At most 31 bytes.
    QByteArray name;
    // Whether the file has it in 16 bits, which is enough for a colour and
    // half the size, rather than in the 32 a depth or a number needs.
    bool half = false;
    // A number per pixel, row by row from the top left.
    QVector<float> values;
};

struct Image {
    QSize size;
    QVector<Channel> channels;
    // Texts of the file's own beside the standard ones, by name.
    QMap<QByteArray, QByteArray> texts;
    // The channel's values, or null when it has none of the name.
    const QVector<float> *channel(const QByteArray &name) const;
};

QByteArray toBytes(const Image &image);
// False with *error a sentence when it can't be read.
bool fromBytes(const QByteArray &bytes, Image *image, QString *error);
// The whole file is written or none of it.
bool write(const QString &path, const Image &image, QString *error);
bool read(const QString &path, Image *image, QString *error);

} // namespace ExrFile
