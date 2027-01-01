#pragma once

#include <QByteArray>
#include <QColor>
#include <QObject>
#include <QQmlParserStatus>
#include <QString>
#include <QUrl>
#include <QVector3D>
#include <QVector>
#include <functional>

// The light probes for the sky and image environments (see environment.h),
// prefiltered here on the CPU and handed to Qt Quick 3D as a KTX file that
// carries its baker's tag, as src/studio.ktx does, so it is used as it is.
// Given an unfiltered panorama, Qt Quick 3D would prefilter it on the GPU on
// every render's first frame, a cube of 512 a side at 1024 samples a pixel:
// about 1.25 s. Baked here, a sky takes a few tens of milliseconds and an
// image a few hundred, and the result is kept in the user's cache (see
// ProbeCache) so the next render of it only reads a file.
//
// The KTX is what Qt's own baker writes (tools/bake-studio-probe.py reads
// one): an RGBA16F cube map, six levels from size down, level L for L < 5
// the light reflected at roughness L / 4 (GGX, alpha the roughness
// squared), and the last the light a matte surface gets, the cosine-
// weighted mean over its hemisphere. Qt reads the levels so: a glossy
// surface by its roughness, a matte one from the last.

// A way to look, of unit length, to the light from it, in linear RGB.
using Radiance = std::function<QVector3D(const QVector3D &direction)>;

namespace ProbeBake {
constexpr int levels = 6;
// Bumped whenever what a bake makes changes, so caches made before are
// never read again.
constexpr int version = 1;

// The way the texel at x, y of a cube face looks, of unit length; faces +X,
// -X, +Y, -Y, +Z, -Z, as KTX stores them, x and y from the face's first
// texel. Qt Quick 3D samples the cube with the world's own way (at the
// environment's rotation 0), as a probe of coloured sides showed, so this
// is the way in the world too.
QVector3D texelDirection(int face, int size, double x, double y);

// The prefiltered KTX of a light: sharp for the first level, what a mirror
// reflects and what shows behind the scene, and soft for the rest, so a
// sun's disc can be in the one and left to its own light in the others.
// size is the first level's side, a power of two of at least 32.
QByteArray bake(const Radiance &sharp, const Radiance &soft, int size);

// Whether data is a KTX this bake wrote, whole: its header, tag and size.
bool isBaked(const QByteArray &data);

// A baked KTX with all of its light this many times as strong; empty for what
// isn't one.
QByteArray times(QByteArray data, float by);

// Reads every level of a baked KTX back, each face's texels in RGB, for
// tests: levels[level][face] has size >> level squared texels.
QVector<QVector<QVector<QVector3D>>> read(const QByteArray &data, int *size = nullptr);
} // namespace ProbeBake

// An equirectangular panorama in linear RGB: x once around, y from straight
// up in the first row to straight down in the last, as an image file has
// it. It lies as Qt Quick 3D lays an image probe it is given: its left
// edge faces -X, a quarter of the way along -Z, its middle +X and three
// quarters along +Z.
struct Panorama {
    int width = 0;
    int height = 0;
    QVector<QVector3D> pixels;

    bool isNull() const { return pixels.isEmpty(); }
    // The light from a way, bilinear, in the world (rotation 0).
    QVector3D radiance(const QVector3D &direction) const;
};

namespace PanoramaFile {
// Larger files are refused before reading, and panoramas wider than
// asked for are halved as they are read until they fit, so memory stays
// small whatever the file.
constexpr qint64 maxBytes = 512LL * 1024 * 1024;
constexpr int maxWidth = 2048;
// One that is seen behind the scene is read finer than one that only lights
// it: a camera sees a sixth of it across the whole picture.
constexpr int maxSeenWidth = 4096;
constexpr int maxSide = 65536;

// Reads a Radiance .hdr, or a PNG or JPEG as low range (its sRGB turned to
// linear light), or returns a null panorama with why in error.
Panorama read(const QString &path, QString *error, int widest = maxWidth);
// The same from bytes, for the .hdr reader's tests.
Panorama readHdr(const QByteArray &data, QString *error, int widest = maxWidth);
// What the plain render multiplies one by, so any image lights a scene about
// as well: a file's own numbers may be of any size.
float lightScale(const Panorama &panorama);
} // namespace PanoramaFile

// The sky made in code: a clear sky lit by a sun at height degrees above
// the horizon, with its sun towards rotation 0's sun way. Low, the light is
// warm and dim and the sky glows orange round the sun; high, it is neutral
// and the sky blue. The sun's own light is a directional light with a
// shadow (sunColor, sunBrightness), so the sky's levels for rough surfaces
// leave its disc out, and only a mirror and the visible sky show it.
namespace SkyModel {
// The way to the sun at rotation 0: height degrees up, at the studio key
// light's bearing, in front of and a little right of a camera looking down
// -Z, so a scene turned from the studio to the sky keeps its shadows.
QVector3D sunDirection(double height);
// The sun's light: its colour, and its brightness as a light's strength,
// so a surface facing it gets about LightLevel::sunFactor times it.
QColor sunColor(double height);
double sunBrightness(double height);
// The sky's own light from a way, with or without the sun's disc.
QVector3D radiance(const QVector3D &direction, double height, bool withSun);

// The same with what depends only on the height worked out once, for a
// bake, which asks for the light hundreds of thousands of times.
class Sky {
public:
    explicit Sky(double height);
    QVector3D radiance(const QVector3D &direction, bool withSun) const;
    // All of it, with the sun, as an image that wide and half as high.
    Panorama panorama(int width) const;

private:
    QVector3D sun, zenith, horizon, glow, colour, ground;
    float level = 1, daylightShare = 1, discInner = 1, discOuter = 1;
};
} // namespace SkyModel

// Where baked probes are kept between runs: the user's cache, under
// omablend/environment, a file per probe named by a hash of what made it
// and the bake's version. A file is written beside its place and renamed
// into it, so a reader never sees half of one; one that fails its check
// on reading is baked again. The folder is kept under maxBytes by removing
// the least recently used files. Wherever it can't be written, the probe
// goes to a temporary folder for the run instead.
namespace ProbeCache {
constexpr qint64 maxBytes = 64LL * 1024 * 1024;

QString folder();
// The file holding the baked probe for key, baking it with make when there
// is none or it is broken; empty with error set when it can't be had.
// fromCache says whether it was there already.
QString file(const QByteArray &key, const std::function<QByteArray()> &make, bool *fromCache, QString *error);
// Removes the least recently used files until the folder fits, never keep.
void trim(const QString &keep = {});
} // namespace ProbeCache

// The probe of an environment for QML: give it the kind, the image's path
// and the sun's height, and it says where the baked file is, or what is
// wrong. The studio needs nothing from it. The bake is done at once, when a
// property changes (once all are set, as QML makes it), so a render's first
// frame already has it.
class EnvironmentProbe : public QObject, public QQmlParserStatus {
    Q_OBJECT
    Q_INTERFACES(QQmlParserStatus)
    Q_PROPERTY(QString kind READ kind WRITE setKind NOTIFY inputChanged)
    Q_PROPERTY(QString image READ image WRITE setImage NOTIFY inputChanged)
    Q_PROPERTY(double sunHeight READ sunHeight WRITE setSunHeight NOTIFY inputChanged)
    // The baked KTX, or empty when the studio is used (asked, or as a
    // stand-in when the image can't be read).
    Q_PROPERTY(QUrl source READ source NOTIFY changed)
    // What is wrong with the image, or empty.
    Q_PROPERTY(QString problem READ problem NOTIFY changed)
    // The sky's sun, as SkyModel has it, for a directional light: its
    // rotation as a light's euler angles at the environment's rotation 0.
    Q_PROPERTY(QColor sunColor READ sunColor NOTIFY changed)
    Q_PROPERTY(double sunBrightness READ sunBrightness NOTIFY changed)

public:
    explicit EnvironmentProbe(QObject *parent = nullptr);

    void classBegin() override { m_building = true; }
    void componentComplete() override;

    QString kind() const { return m_kind; }
    QString image() const { return m_image; }
    double sunHeight() const { return m_sunHeight; }
    void setKind(const QString &kind);
    void setImage(const QString &image);
    void setSunHeight(double height);

    QUrl source() const { return m_source; }
    QString problem() const { return m_problem; }
    QColor sunColor() const { return SkyModel::sunColor(m_sunHeight); }
    double sunBrightness() const { return SkyModel::sunBrightness(m_sunHeight); }

    // The baked file for a sky or an image, or empty with error, as the
    // property would have it; for the command line's own check too.
    static QString bakedFile(const QString &kind, const QString &image, double sunHeight, QString *error,
                             bool *fromCache = nullptr);

signals:
    void inputChanged();
    void changed();

private:
    void update();

    bool m_building = false;
    QString m_kind = "studio";
    QString m_image;
    double m_sunHeight = 35;
    QUrl m_source;
    QString m_problem;
};

// A baked probe with its light made stronger or weaker in the file itself, for
// scenes with glass. Quick 3D (6.12) multiplies a probe by probeExposure only
// where it also maps tones, which it doesn't in the picture of the solid things
// that glass is seen through: with the studio at 0.35 all that was behind glass
// was lit by nearly three times as much as beside it.
//   DimmedProbe { from: "qrc:/studio.ktx"; by: 0.35 }
class DimmedProbe : public QObject, public QQmlParserStatus {
    Q_OBJECT
    Q_INTERFACES(QQmlParserStatus)
    // A KTX as ProbeBake writes it; empty for none to make.
    Q_PROPERTY(QUrl from READ from WRITE setFrom NOTIFY inputChanged)
    Q_PROPERTY(double by READ by WRITE setBy NOTIFY inputChanged)
    // The file, or empty where there is none or it couldn't be made.
    Q_PROPERTY(QUrl source READ source NOTIFY sourceChanged)

public:
    explicit DimmedProbe(QObject *parent = nullptr) : QObject(parent) {}
    ~DimmedProbe() override;

    void classBegin() override { m_building = true; }
    void componentComplete() override;

    QUrl from() const { return m_from; }
    void setFrom(const QUrl &from);
    double by() const { return m_by; }
    void setBy(double by);
    QUrl source() const { return m_source; }

signals:
    void inputChanged();
    void sourceChanged();

private:
    void update();

    bool m_building = false;
    QUrl m_from, m_source;
    double m_by = 1;
    QByteArray m_data; // What is at m_from.
    QStringList m_files;
};
