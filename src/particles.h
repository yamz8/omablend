#pragma once

#include <QColor>
#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector3D>
#include <QVector>

#include <climits>
#include <functional>

struct SceneObject;

// Particles: many small things an object gives off, as sparks, rain, snow,
// dust, embers, confetti, leaves or smoke.
//
// These are the settings, which are all the file has. Where the particles are
// at a frame is worked out from them and the scene (particlescene.h), the same
// every time: what is drawn by chance is a function of a particle's number and
// the seed.
//
// Lengths are scene units, taken as metres, and times seconds, but for the
// frames it begins and ends at.
struct Particles {
    // An object may have several, as rain and mist, told apart by name.
    QString name = QStringLiteral("Particles");

    // What they are born of. The object's own come from it at a rate; a splash
    // is born where one of those hits, a burst where one is gone, and a trail
    // all along its way. Those are settings within settings, and have none of
    // their own.
    enum class Born { Own, Splash, Burst, Trail };
    Born born = Born::Own;
    enum class Emit { Surface, Volume, Point };
    Emit emitFrom = Emit::Surface;
    // On the surface: how thickly, by a painted attribute from 0 to 1, and on
    // which of the object's materials; empty for everywhere alike.
    QString where, part;
    // So many a second (of a trail, for each it follows), or, when count is
    // above 0, so many in all: at once, or spread until `to`. Of a splash or a
    // burst it is how many at each.
    double rate = 200;
    int count = 0;
    // The frames it begins and ends at: unset, the scene's first, and never.
    static constexpr int unset = INT_MIN;
    int from = unset, to = unset;
    float life = 2, lifeSpread = 0.2f;

    // How they leave: with a speed, along the surface's normal or a direction
    // in the object's own axes, up to `cone` degrees off it, below 0 for what
    // suits; and how much they have of the speed of where they leave from.
    float speed = 1, speedSpread = 0.3f;
    QVector3D direction;
    float cone = -1;
    float inherit = 0;

    // What moves them: gravity as a share of the real one, down; the air, going
    // at `wind` and swirling as fast as `turbulence` in swirls that size; and
    // how strongly that takes them along, a second, below 0 for what suits.
    float gravity = 1;
    QVector3D wind;
    float turbulence = 0, turbulenceSize = 1;
    float drag = -1;

    // What they hit, by lasting ids, and what they do then. Those born of
    // others hit what those do.
    QVector<QString> over;
    enum class Hit { Bounce, Stick, Die };
    Hit onHit = Hit::Bounce;
    float bounce = 0.4f, friction = 0.3f;

    // What each looks like, and how large it is from side to side; copies of
    // an object, by its lasting id, are that times as large as it.
    enum class Look { Ball, Streak, Flake, Square, Puff, Copies };
    Look look = Look::Ball;
    QString copies;
    float size = 0; // 0 for what suits: 0.02, or 1 for copies.
    float sizeSpread = 0.3f;
    // One colour, or several, of which each has one by chance, or those it
    // goes through as it ages. A copy keeps its object's unless one is given.
    QColor color;
    QVector<QColor> colors, colorOverLife;
    // Shares of its size, its glow and its opacity as it ages, evenly spread.
    QVector<float> sizeOverLife, glowOverLife, opacityOverLife;
    float glow = 0;
    float opacity = 0.3f; // Of a puff, through its middle.
    float roughness = 0.5f, metallic = 0;
    float transmission = 0; // As clear as water, 1.
    // For how many seconds of its way a streak is long.
    float streak = 0.02f;
    // How many times a second it turns, about an axis of its own, or whether
    // it is turned to where it goes, its +Z ahead.
    float spin = -1; // Below 0 for what suits.
    bool ahead = false;

    int seed = 1;
    // Whether the object itself is seen. Rain needs a cloud to fall from, and
    // nobody wants to see a flat square in the sky.
    bool showEmitter = true;

    // Those born of these: at most one of each kind.
    QVector<Particles> children;

    bool operator==(const Particles &other) const;
    bool operator!=(const Particles &other) const { return !(*this == other); }

    // What the fields left to suit come to.
    float ownDrag() const { return drag >= 0 ? drag : (wind.isNull() && turbulence <= 0) ? 0 : 1; }
    float ownCone() const;
    float ownSize() const { return size > 0 ? size : look == Look::Copies ? 1 : look == Look::Puff ? 0.3f : 0.02f; }
    float ownSpin() const { return spin >= 0 ? spin : ahead ? 0 : look == Look::Flake || look == Look::Square || look == Look::Copies ? 0.7f : 0; }
    QColor ownColor() const { return color.isValid() ? color : QColor("#e8e8e8"); }
    // Whether copies are coloured by this rather than as their object is.
    bool tints() const { return color.isValid() || !colors.isEmpty() || !colorOverLife.isEmpty(); }
    // About how many are alive at most, of its own.
    double aliveAtMost() const;
    const Particles *bornOf(Born kind) const;
    // Whether both move alike, whatever they look like.
    bool sameMotion(const Particles &other) const;
};

constexpr int maxParticleSets = 8;           // On one object.
constexpr int maxParticles = 1000000;        // Of one set alive at once, those born of them included.
constexpr int maxBornAtEach = 1000;         // Of a splash or a burst.
constexpr double maxTrailRate = 10000;       // A second, behind each.
constexpr int maxShownParticles = 200000;    // Of one set, in the window, which draws them again at each move.
constexpr int maxDrawnParticles = 4000000;   // Of a whole scene, in the plain render.
constexpr int maxTracedCopies = 1000000;

// As the file and the operation have it: only what isn't as it starts.
QJsonObject particlesToJson(const Particles &particles);
// Reads what is given over `particles`. False, with why in English, when a
// field is out of its bounds or none of a set's. `over` and `copies` are
// lasting ids.
bool particlesFromJson(const QJsonObject &json, Particles *particles, QString *why);

// Has them hit, and be copies of, the objects these ids were exchanged for.
void exchangeParticles(QVector<Particles> *sets, const QHash<QString, QString> &keys);

// The same with each object's name for its id, for people to read.
QJsonObject particlesNamed(QJsonObject json, const std::function<QString(const QString &key)> &nameOf);

// Whether the object is there only to give off particles.
bool onlyEmits(const SceneObject &object);
// Whether what it gives off is seen, of an object as shown (see shownscene.h).
bool particlesSeen(const SceneObject &shown);

QString lookName(Particles::Look look);
QString bornName(Particles::Born born);
