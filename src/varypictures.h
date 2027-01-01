#pragma once

#include <QByteArray>
#include <QColor>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVariantMap>
#include <QVector>
#include <QVector2D>
#include <QVector3D>

#include <memory>

#include "backend.h"

class QThread;

// Pictures the quick render and the window look up, in place of running a
// vary's formulas on the graphics card (see vary.h). The processor works the
// formulas out; the card only samples the pictures, through the same path as
// an image texture. The traced render does not use these: it runs the formulas
// itself, exactly.
//
// An export has them made too (see varyexport.h).

// How large one picture may be, and how much of them a scene may hold.
struct VaryBudget {
    static constexpr int minSize = 16, maxSize = 4096;
    // Uncompressed, as the card holds them. A shared picture is counted once.
    // A roughness or metallic map is one byte there.
    static constexpr qint64 mostBytes = 256ll << 20;
};

// The view the pictures are sized for. Unknown, every object gets a modest
// picture rather than none.
struct VaryView {
    QSize picture{256, 256};
    QVector3D eye;
    QVector3D ahead{0, 0, -1};
    QVector3D right{1, 0, 0};
    QVector3D up{0, 1, 0};
    float tanHalf = 0.4663f; // tan of half a 50 degree lens.
    float parallel = 0;      // Scene units from top to bottom; 0 is perspective.
    bool known = false;
};

// The longer side of the object in that view, in pixels.
int varyFootprint(const SceneObject &object, const VaryView &view);
// How many points have been looked through for that, ever. A test counts these.
qint64 footprintWork();
// The view a camera would render at that picture size.
VaryView varyView(const SceneObject &camera, const QSize &picture);

// What one material of one object is drawn with. A picture, or numbers, or
// nothing when the formulas change nothing and the plain material is exact.
struct VaryDraw {
    int id = 0;
    int part = 0;
    bool nothing = false;
    bool constant = false;
    bool refused = false;
    bool shrunk = false;
    bool pictures = false;
    QString share;
    QString problem;
    QColor color{"#ffffff"};
    float roughness = 1, metallic = 0, emission = 0;
    bool setColor = false, setRough = false, setMetal = false, setGlow = false;
    // As textureMap() has a texture, for ObjectMaterial. Empty for none.
    QVariantMap texture;
    // The pictures themselves, for a test. The window is given the same images
    // in memory, named so a material can load them as it loads a file.
    QImage colorImage, roughnessImage, metallicImage, emissionImage, normalImage, occlusionImage;
    // The coordinates the pictures were laid out on, packed as coordinates().
    QByteArray layout;
    qint64 bytes = 0;
};

struct VaryScene {
    QVector<VaryDraw> draws;
    qint64 bytes = 0;
    int pictures = 0; // Shared ones once,
    int made = 0;     // and those of them that weren't there already.
    QStringList problems;
    const VaryDraw *find(int id, int part) const;
};

// Works the pictures out now. `budget` is the most bytes they may come to.
VaryScene varyPictures(const QVector<SceneObject> &objects, const VaryView &view, qint64 budget = VaryBudget::mostBytes);
// The same, with a footprint given for each object id. One with none gets 256.
VaryScene varyPictures(const QVector<SceneObject> &objects, const QHash<int, int> &pixels, qint64 budget = VaryBudget::mostBytes);
// The same for another program, which may show them from any distance: the charts
// lie four times as far apart, so that a copy a quarter of the size still has none
// of one chart's colour in another, and there is a border, as it may be repeated.
VaryScene varyPicturesForFile(const QVector<SceneObject> &objects, const QHash<int, int> &pixels);
// Triangle-texel tests the last varyPictures made, so a test can see the raster
// walks the texels a triangle covers rather than every triangle at every texel.
qint64 varyRasterTries();

// The coordinates layoutOf lays a picture on, so a test can time that alone
// and check the charts. Empty, with why, when it can't.
QVector<QVector<QVector2D>> pictureLayout(const PolyMesh &mesh, const QVector3D &scale, int size, QString *why = nullptr);
// What VaryDraw::layout holds, unpacked: for each face its corners'. Empty when
// there are none.
QVector<QVector<QVector2D>> coordinatesOf(const QByteArray &layout);
// Checks the last pictureLayout on this thread made. A test bounds this
// instead of the clock. Zero when the mesh was small enough to keep the
// careful unwrap.
qint64 pictureLayoutWork();

// What describe says when pictures were refused or made coarser than the view.
struct VaryFault {
    int id = 0; // Of the object, or the first of those that share the picture.
    QString text;
};
QVector<VaryFault> varyPictureFaults(const QVector<SceneObject> &objects, const VaryView &view);

// The last pictures, made again on a thread so the window never waits for
// them. A render calls prepare and does wait: the picture it saves has to
// include them. mesh() is the mesh the pictures were laid out on, by the
// share named in the draw map.
class VaryPictureStore : public QObject {
    Q_OBJECT
    Q_PROPERTY(int revision READ revision NOTIFY revisionChanged)

public:
    explicit VaryPictureStore(QObject *parent = nullptr);
    ~VaryPictureStore() override;

    int revision() const { return m_revision; }
    QVariantMap drawMap(int id, int part) const;
    // The coordinates the pictures were laid out on, one face after another,
    // for the mesh as it is now: a bend carries them along.
    Q_INVOKABLE QByteArray coordinates(const QString &share) const;
    QStringList problems() const { return m_problems; }

    // Starts a thread when what is shown needs new pictures. Returns at once,
    // and the last pictures stay until the new ones are ready.
    void request(const QVector<SceneObject> &objects, const VaryView &view);
    // The same, and does not return until those pictures are the ones shown.
    void prepare(const QVector<SceneObject> &objects, const VaryView &view);

    // A picture kept by its share key, so a later request makes only what is
    // missing. The names are what a material loads; empty until it is handed over.
    struct Kept {
        QImage color, roughness, metallic, emission, normal, occlusion;
        QString alpha; // What its clear parts do (see textureMap()), and
        double cutoff = 0.5; // where "cut" cuts.
        QByteArray layout;
        float emissionFactor = 0;
        qint64 bytes = 0;
        int wanted = 0; // The side it would have with room for it.
        QString colorName, roughName, metalName, glowName, normalName, occlusionName;
        QVariantMap texture;
    };
    // How many it has worked out, not reused. A test counts these.
    qint64 made() const { return m_made; }

signals:
    void revisionChanged();

private:
    struct Ready;
    void start(const QVector<SceneObject> &objects, const VaryView &view);
    void adopt(const std::shared_ptr<Ready> &ready);
    qint64 m_made = 0;

    int m_revision = 0;
    bool m_running = false, m_again = false;
    QString m_key;
    VaryView m_view, m_againView;
    QVector<SceneObject> m_againObjects;
    QHash<QString, QByteArray> m_coordinates;
    QHash<qint64, QVariantMap> m_draws;
    QHash<QString, Kept> m_kept;
    QStringList m_problems;
    QThread *m_thread = nullptr;
    std::shared_ptr<Ready> m_pending;
};
