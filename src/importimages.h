#pragma once

#include <QByteArray>
#include <QHash>
#include <QImage>
#include <QString>
#include <QVector>
#include <array>

#include "texture.h"

struct ObjImport;
class HeldImages;

// The images an imported model brings with it. A reader hands them on as
// bytes, touching nothing but the file it reads, and names them in its
// objects' textures by a mark, ":import/3", which is no path a scene takes.
// placeImages() then writes them where the scene can find them (see
// heldimages.h) and puts the paths in the marks' place.
//
// Only PNG, JPEG and WebP are read, told by their own first bytes and never
// by a name, and a WebP is kept as a PNG, which every Qt can read.

struct ImportedImage {
    QString name; // The file name it would like, "oak.png".
    QByteArray bytes;
};

// "png", "jpg" or "webp" by the bytes' own beginning, or empty for anything
// else.
QString imageSuffix(const QByteArray &bytes);

// The image's pixels, or a null image with *why, a clause such as "it isn't
// a PNG, a JPEG or a WebP", for one that can't be read or is too large.
QImage importedPixels(const QByteArray &bytes, QString *why);

// What a reader gathers a model's images in: the same bytes are kept once,
// however many of its materials use them.
class ImageStore {
public:
    // The most the images of one model may come to, in bytes, as a small
    // file can name the same piece of itself over and over, and in pixels
    // that have to be decoded, which take the time.
    static constexpr qint64 maxBytes = 256ll * 1024 * 1024;
    static constexpr qint64 maxPixels = 1ll << 30;

    // Takes an image as it is and returns its mark, or returns an empty
    // string with *why. The name is only a wish: it is cleaned of anything
    // but letters, digits, dots, dashes and underscores, and gets the ending
    // its bytes call for.
    QString add(const QString &name, const QByteArray &bytes, QString *why);
    // The same for pixels worked out here, kept as a PNG.
    QString add(const QString &name, const QImage &pixels, QString *why);
    // importedPixels(), counted against maxPixels.
    QImage pixels(const QByteArray &bytes, QString *why);

    QVector<ImportedImage> images;

private:
    QHash<QByteArray, QString> m_marks; // By the bytes' hash.
    qint64 m_bytes = 0;
    qint64 m_pixels = 0;
};

// One channel of an image, 0 red to 2 blue and 3 its alpha, looked at as a map of a single
// number. `even` says it is as good as the same all over; `value` is that
// number, or the middle one of an uneven map, from 0 to 1.
struct ChannelLook {
    bool even = true;
    float value = 1;
};
ChannelLook lookAtChannel(const QImage &pixels, int channel);
// The channel as a grey image, which is how a roughness map is held here.
QImage greyOf(const QImage &pixels, int channel);
// A name for one channel of an image called this, as "crate-metallic".
QString nameOfChannel(const QString &name, const QString &what);

// Whether a file's texture is cut out or soft, where the file has a picture of
// what is clear and doesn't say which: by the picture, as for one put on here.
TextureAlpha alphaOf(const QImage &pixels, bool grey);
// What glows by an image of its own, multiplied by this much light (linear) of
// each colour: how strongly is the material's, and the image itself takes on
// what of it isn't white. Empty with *why for one that can't be read, or with
// none where it doesn't glow at all.
QString glowImage(ImageStore *images, const QString &name, const QByteArray &bytes, std::array<double, 3> times, float *emission, QString *why);

// Writes the model's images into the folder of the ones held, and gives its
// textures their paths. One that can't be written is gone without, and
// leftOut says so.
void placeImages(ObjImport *model, HeldImages *held);

// readModel(), with its images placed.
ObjImport readModelWithImages(const QString &path, HeldImages *held);
