// Keyframe animation on its own: what a track's value is at any frame, how a
// pose takes the values of its tracks, the names channels and eases go by in
// files, and the key edits, which must always leave tracks sorted, one key
// per frame and none empty. Also the frame and time arithmetic of a Timing.
//
// Nothing here needs a scene or a window.

#include <QJsonArray>
#include <QJsonObject>
#include <QElapsedTimer>
#include <QRandomGenerator>
#include <QTest>

#include <cmath>
#include <limits>

#include "animation.h"

namespace {

bool near(const QVector3D &a, const QVector3D &b, float tolerance = 1e-5f) { return (a - b).length() <= tolerance; }
QString str(const QVector3D &v) { return QString("(%1, %2, %3)").arg(v.x()).arg(v.y()).arg(v.z()); }
#define COMPARE_VECTOR(actual, expected)                                                                               \
    QVERIFY2(near((actual), (expected)), qPrintable(QString("%1, expected %2").arg(str(actual), str(expected))))

const Channel allChannels[] = {Channel::Position, Channel::Rotation,  Channel::Scale,       Channel::Color,
                               Channel::Metallic, Channel::Roughness, Channel::Emission,    Channel::Strength,
                               Channel::FieldOfView, Channel::Visible};
const Ease allEases[] = {Ease::Constant, Ease::Linear, Ease::Smooth, Ease::Through, Ease::EaseIn, Ease::EaseOut,
                         Ease::Overshoot, Ease::Bounce, Ease::Anticipate, Ease::AnticipateOvershoot, Ease::Elastic,
                         Ease(0.68f, -0.6f, 0.32f, 1.6f)};

Track track(Channel channel, std::initializer_list<Key> keys) { return Track{channel, QVector<Key>(keys)}; }

QVector3D at(const Track &t, double frame) {
    QVector3D value(-999, -999, -999);
    if (!valueAt(t, frame, &value))
        qWarning("valueAt failed");
    return value;
}

// Every invariant the editing functions promise.
QString broken(const QVector<Track> &tracks) {
    for (qsizetype i = 0; i < tracks.size(); ++i) {
        const Track &t = tracks[i];
        if (t.keys.isEmpty())
            return QString("track %1 is empty").arg(i);
        if (t.keys.size() > maxKeysPerTrack)
            return QString("track %1 is overfull").arg(i);
        for (qsizetype j = i + 1; j < tracks.size(); ++j)
            if (tracks[j].channel == t.channel)
                return QString("channel %1 has two tracks").arg(channelName(t.channel));
        if (i > 0 && int(tracks[i - 1].channel) >= int(t.channel))
            return QString("tracks out of channel order at %1").arg(i);
        for (qsizetype k = 1; k < t.keys.size(); ++k)
            if (t.keys[k - 1].frame >= t.keys[k].frame)
                return QString("track %1 keys out of order at %2").arg(i).arg(k);
    }
    return {};
}

} // namespace

class AnimationTests : public QObject {
    Q_OBJECT
private slots:
    // --- Names ---------------------------------------------------------------

    void channelNamesRoundTrip() {
        QStringList seen;
        for (Channel c : allChannels) {
            const QString name = channelName(c);
            QVERIFY(!name.isEmpty());
            QVERIFY2(!seen.contains(name), qPrintable(name));
            seen << name;
            Channel back = Channel::Position;
            QVERIFY(channelFromName(name, &back));
            QCOMPARE(back, c);
        }
        QCOMPARE(seen, QStringList({"position", "rotation", "scale", "color", "metallic", "roughness", "emission",
                                    "strength", "fov", "visible"}));
    }

    void easeNamesRoundTrip() {
        QStringList seen;
        for (Ease e : allEases) {
            if (e.kind == Ease::Curve)
                continue;
            Ease back = Ease::Constant;
            QVERIFY(easeFromName(easeName(e), &back));
            QCOMPARE(back, e);
            seen << easeName(e);
        }
        QCOMPARE(seen, QStringList({"constant", "linear", "smooth", "through", "easeIn", "easeOut", "overshoot", "bounce",
                                    "anticipate", "anticipateOvershoot", "elastic"}));
        QCOMPARE(seen, easeNames());
    }

    // The numbers are from a program that isn't ours, halving with 50 digits.
    void curvesAreAsCssHasThem_data() {
        QTest::addColumn<QVector<float>>("points");
        QTest::addColumn<QVector<double>>("wanted"); // At a tenth, a quarter, a half, three quarters and nine tenths of the time.
        const auto row = [](const char *name, const QVector<float> &points, const QVector<double> &wanted) { QTest::newRow(name) << points << wanted; };
        row("css ease", {0.25f, 0.1f, 0.25f, 1}, {0.094796306, 0.408510591, 0.802403388, 0.960458978, 0.994316477});
        row("fast middle", {0.7f, 0, 0.1f, 1}, {0.007995761, 0.070419778, 0.748384686, 0.965139926, 0.995423315});
        row("off at once", {0.16f, 1, 0.3f, 1}, {0.494390617, 0.825622301, 0.971779105, 0.997677067, 0.999878348});
        row("shoots away", {0.7f, 0, 0.84f, 0}, {0.000121652, 0.002322933, 0.028220895, 0.174377699, 0.505609383});
        row("back and past", {0.68f, -0.6f, 0.32f, 1.6f}, {-0.072823181, -0.097707742, 0.500000000, 1.097707742, 1.072823181});
        row("far past", {0.3f, 1.8f, 0.6f, 1}, {0.507791788, 0.966690328, 1.176978295, 1.079673872, 1.015282797});
        // Upright in the middle, and at both ends.
        row("upright middle", {1, 0, 0, 1}, {0.003761675, 0.029724606, 0.5, 0.970275394, 0.996238325});
        row("upright ends", {0, 1, 1, 0}, {0.387400317, 0.479055467, 0.5, 0.520944533, 0.612599683});
        row("even, all at the start", {0, 0, 0, 0}, {0.1, 0.25, 0.5, 0.75, 0.9});
        row("even, all at the end", {1, 1, 1, 1}, {0.1, 0.25, 0.5, 0.75, 0.9});
    }

    void curvesAreAsCssHasThem() {
        QFETCH(QVector<float>, points);
        QFETCH(QVector<double>, wanted);
        const Ease ease(points[0], points[1], points[2], points[3]);
        const Track t = track(Channel::Position, {{0, {0, 0, 10}, ease}, {100, {1, 0, 20}, Ease::Linear}});
        const double frames[] = {10, 25, 50, 75, 90};
        for (int i = 0; i < 5; ++i) {
            const QVector3D got = at(t, frames[i]);
            QVERIFY2(std::abs(ease.shareAt(frames[i] / 100) - wanted[i]) < 3e-6, qPrintable(QString("%1 is %2, not %3").arg(frames[i]).arg(ease.shareAt(frames[i] / 100)).arg(wanted[i])));
            QVERIFY(std::abs(got.x() - wanted[i]) < 3e-6);
            QVERIFY(std::abs(got.z() - (10 + 10 * wanted[i])) < 3e-5);
            QCOMPARE(got.y(), 0.0f); // What stays, stays.
        }
        QCOMPARE(at(t, 0), QVector3D(0, 0, 10));
        QCOMPARE(at(t, 100), QVector3D(1, 0, 20));
        QCOMPARE(at(t, 1000), QVector3D(1, 0, 20));
    }

    // Whatever the points, each time has one place on the curve and it is found.
    void everyCurveIsFollowed() {
        QRandomGenerator random(5);
        for (int round = 0; round < 3000; ++round) {
            const auto x = [&] { return random.bounded(4) ? float(random.generateDouble()) : float(random.bounded(2)); };
            const Ease ease(x(), float(random.bounded(6.0) - 3), x(), float(random.bounded(6.0) - 3));
            for (int i = 1; i < 40; ++i) {
                // Going the other way: from a place on the curve, its time and its way.
                const double s = i / 40.0, l = 1 - s;
                const double time = 3 * l * l * s * ease.x1 + 3 * l * s * s * ease.x2 + s * s * s, way = 3 * l * l * s * ease.y1 + 3 * l * s * s * ease.y2 + s * s * s;
                // Where it is upright, a hair of time is much of the way.
                const double slope = 3 * l * l * ease.x1 + 6 * l * s * (double(ease.x2) - ease.x1) + 3 * s * s * (1 - ease.x2);
                if (slope > 1e-3)
                    QVERIFY2(std::abs(ease.shareAt(time) - way) < 1e-9, qPrintable(easeName(ease)));
            }
        }
    }

    void theReadyOnesGoWhereTheySay() {
        const auto ends = [](Ease ease) {
            double low = 9, high = -9;
            for (int i = 0; i <= 1000; ++i)
                low = std::min(low, ease.shareAt(i / 1000.0)), high = std::max(high, ease.shareAt(i / 1000.0));
            return QPair<double, double>(low, high);
        };
        QVERIFY(std::abs(ends(Ease::Anticipate).first + 0.1) < 1e-3 && ends(Ease::Anticipate).second <= 1);
        QVERIFY(std::abs(ends(Ease::AnticipateOvershoot).first + 0.1) < 1e-3 && std::abs(ends(Ease::AnticipateOvershoot).second - 1.1) < 1e-3);
        QVERIFY(ends(Ease::Elastic).first >= 0 && std::abs(ends(Ease::Elastic).second - 4.0 / 3) < 3e-3);
        // Worked out by themselves: the turns of the spring, and Anticipate's own cubic.
        for (const auto &[time, way] : {std::pair(1 / 12.0, 0.7992), std::pair(2 / 12.0, 1.33516), std::pair(4 / 12.0, 0.89011), std::pair(6 / 12.0, 1.03846)})
            QVERIFY(std::abs(Ease(Ease::Elastic).shareAt(time) - way) < 1e-5);
        for (double t : {0.2, 0.5, 0.8})
            QVERIFY(std::abs(Ease(Ease::Anticipate).shareAt(t) - (2.70158 * t * t * t - 1.70158 * t * t)) < 1e-12);
        // The speeds said are those they have.
        for (const Ease &ease : allEases) {
            if (ease.kind == Ease::Constant || ease.kind == Ease::Through)
                continue;
            constexpr double h = 1e-7;
            QVERIFY2(std::abs((ease.shareAt(h) - ease.shareAt(0)) / h - ease.startSpeed()) < 1e-3, qPrintable(easeName(ease)));
            // Bounce comes down on the key at some speed, but what goes on from
            // it has always begun at rest, and old scenes are to stay as they are.
            if (ease.kind != Ease::Bounce)
                QVERIFY2(std::abs((ease.shareAt(1) - ease.shareAt(1 - h)) / h - ease.endSpeed()) < 1e-3, qPrintable(easeName(ease)));
            QVERIFY(std::abs(ease.shareAt(0)) < 1e-12 && std::abs(ease.shareAt(1) - 1) < 1e-12);
        }
    }

    // As far as it likes where there is room, and to the edge where there is none.
    // What a named ease is shaped from by hand moves as it did, so that taking
    // hold of a handle changes nothing by itself.
    void aNamedEaseIsShapedFromItsOwnCurve() {
        for (const Ease::Kind kind : {Ease::Linear, Ease::Smooth, Ease::EaseIn, Ease::EaseOut, Ease::Overshoot, Ease::Anticipate, Ease::AnticipateOvershoot}) {
            const Ease near = curveNear(kind);
            QCOMPARE(near.kind, Ease::Curve);
            double most = 0;
            for (int i = 0; i <= 100; ++i)
                most = std::max(most, std::abs(near.shareAt(i / 100.0) - Ease(kind).shareAt(i / 100.0)));
            // One that draws back and overshoots is two curves joined, which
            // one can only be near.
            const double allowed = kind == Ease::AnticipateOvershoot ? 0.1 : 0.01;
            QVERIFY2(most < allowed, qPrintable(easeName(kind) + ' ' + QString::number(most)));
        }
        const Ease own(0.123456f, -3, 0.9f, 4);
        QCOMPARE(curveNear(own), own);
        for (const Ease::Kind kind : {Ease::Constant, Ease::Bounce, Ease::Elastic})
            QCOMPARE(curveNear(kind), curveNear(Ease::Smooth));
    }

    void aCurveStopsWhereItsChannelDoes() {
        const Ease wild(0.3f, -2, 0.6f, 3);
        const Track free = track(Channel::Position, {{0, {0, 0, 0}, wild}, {40, {1, 0, 0}, wild}});
        const Track rough = track(Channel::Roughness, {{0, {0.2f, 0, 0}, wild}, {40, {0.8f, 0, 0}, wild}});
        const Track size = track(Channel::Scale, {{0, {0.1f, 1, 1}, wild}, {40, {1, 1, 1}, wild}});
        const Track shape{Channel::Shape, {{0, {0, 0, 0}, wild}, {40, {9, 0, 0}, wild}}, "smile"};
        double low = 0, high = 0;
        for (double frame = 0; frame <= 40; frame += 0.25) {
            low = std::min(low, double(at(free, frame).x())), high = std::max(high, double(at(free, frame).x()));
            QVERIFY(at(rough, frame).x() >= 0 && at(rough, frame).x() <= 1);
            QVERIFY(at(size, frame).x() >= 0 && at(size, frame).y() == 1);
            QVERIFY(at(shape, frame).x() <= 10 && at(shape, frame).x() >= -10);
        }
        QVERIFY2(low < -0.4 && high > 1.4, qPrintable(QString("%1 to %2").arg(low).arg(high)));
        // One whose points lie between the keys never leaves them.
        const Track within = track(Channel::Position, {{0, {0, 0, 0}, Ease(0.9f, 1, 0, 0)}, {40, {1, 0, 0}, wild}});
        for (double frame = 0; frame <= 40; frame += 0.25)
            QVERIFY(at(within, frame).x() >= 0 && at(within, frame).x() <= 1);
    }

    // A through takes up the speed of the curve beside it, and rests where that
    // is going the other way.
    void throughJoinsACurve() {
        const auto speeds = [](const Ease &ease) {
            const Track t = track(Channel::Position, {{0, {0, 0, 0}, ease}, {20, {10, 0, 0}, Ease::Through}, {40, {20, 0, 0}, Ease::Through}});
            return QPair<double, double>((at(t, 20).x() - at(t, 19.99).x()) / 0.01, (at(t, 20.01).x() - at(t, 20).x()) / 0.01);
        };
        const auto [in, out] = speeds(Ease(0.3f, 0, 0.8f, 0.9f)); // Half as fast as evenly, 0.5 a frame.
        QVERIFY2(std::abs(in - 0.25) < 0.01 && std::abs(out - 0.25) < 0.01, qPrintable(QString("%1, %2").arg(in).arg(out)));
        QVERIFY(std::abs(speeds(Ease(0.3f, 0, 0.6f, 1.8f)).second) < 0.01);
        // As fast as can be, it still never passes its own keys.
        const Track t = track(Channel::Position, {{0, {0, 0, 0}, Ease(0.3f, 0, 1, 0)}, {20, {10, 0, 0}, Ease::Through}, {40, {20, 0, 0}, Ease::Through}});
        for (double frame = 20; frame <= 40; frame += 0.1)
            QVERIFY(at(t, frame).x() >= 10 && at(t, frame).x() <= 20);
    }

    void easesAsJson() {
        for (const Ease &ease : allEases) {
            Ease back = Ease::Constant;
            QVERIFY(easeFromJson(easeToJson(ease), &back));
            QCOMPARE(back, ease);
        }
        // As it was typed, and nothing for what isn't a curve.
        QCOMPARE(easeToJson(Ease(0.68f, -0.6f, 0.32f, 1.6f)), QJsonValue(QJsonArray{0.68, -0.6, 0.32, 1.6}));
        QCOMPARE(easeName(Ease(0.68f, -0.6f, 0.32f, 1.6f)), QString("[0.68, -0.6, 0.32, 1.6]"));
        QCOMPARE(easeToJson(Ease::Smooth), QJsonValue("smooth"));
        QVERIFY(Ease(0, 0, 0, 0) != Ease(Ease::Linear));
        const auto wrong = [](const QJsonValue &json, const QStringList &said) {
            Ease ease = Ease::Bounce;
            QString why;
            if (easeFromJson(json, &ease, &why) || ease != Ease::Bounce)
                return false;
            return std::all_of(said.cbegin(), said.cend(), [&](const QString &part) { return why.contains(part); });
        };
        QVERIFY(wrong(QJsonArray{0.1, 0, 0.3}, {"four numbers", "this has 3"}));
        QVERIFY(wrong(QJsonArray{1.2, 0, 0.3, 1}, {"x1 is 1.2", "from 0 to 1"}));
        QVERIFY(wrong(QJsonArray{0.2, 0, -0.3, 1}, {"x2 is -0.3", "from 0 to 1"}));
        QVERIFY(wrong(QJsonArray{0.2, "0", 0.3, 1}, {"y1", "four numbers"}));
        QVERIFY(wrong(QJsonArray{0.2, 1e60, 0.3, 1}, {"y1"}));
        QVERIFY(wrong(QJsonValue(), {"smooth", "[x1, y1, x2, y2]"}));
        QVERIFY(wrong(0.5, {"smooth", "[x1, y1, x2, y2]"}));
        QVERIFY(wrong(QJsonObject{{"x1", 0}}, {"[x1, y1, x2, y2]"}));
        QVERIFY(wrong("wobble", {"elastic", "[x1, y1, x2, y2]", "wobble"}));
    }

    void unknownNamesAreRefused() {
        Channel c = Channel::Scale;
        for (const QString &name : {QString(), QString("Position"), QString("fieldOfView"), QString("alpha"),
                                    QString(" position")})
            QVERIFY2(!channelFromName(name, &c), qPrintable(name));
        QCOMPARE(c, Channel::Scale);
        Ease e = Ease::Linear;
        for (const QString &name : {QString(), QString("Smooth"), QString("bezier"), QString("ease")})
            QVERIFY2(!easeFromName(name, &e), qPrintable(name));
        QCOMPARE(e, Ease::Linear);
    }

    void channelSizes() {
        for (Channel c : allChannels) {
            const bool vector = c == Channel::Position || c == Channel::Rotation || c == Channel::Scale
                || c == Channel::Color;
            QCOMPARE(channelSize(c), vector ? 3 : 1);
        }
    }

    void channelFitsTable() {
        // mesh, light, camera.
        struct Row {
            Channel channel;
            bool mesh, light, camera;
        };
        const Row rows[] = {
            {Channel::Position, true, true, true},    {Channel::Rotation, true, true, true},
            {Channel::Scale, true, true, true},       {Channel::Visible, true, true, true},
            {Channel::Color, true, true, false},      {Channel::Metallic, true, false, false},
            {Channel::Roughness, true, false, false}, {Channel::Emission, true, false, false},
            {Channel::Strength, false, true, false},  {Channel::FieldOfView, false, false, true},
        };
        for (const Row &row : rows) {
            QCOMPARE(channelFits(row.channel, true, false, false), row.mesh);
            QCOMPARE(channelFits(row.channel, false, true, false), row.light);
            QCOMPARE(channelFits(row.channel, false, false, true), row.camera);
        }
        // An empty (an object with nothing) still moves and hides.
        QVERIFY(channelFits(Channel::Position, false, false, false));
        QVERIFY(!channelFits(Channel::Color, false, false, false));
    }

    // --- valueAt --------------------------------------------------------------

    void emptyTrackHasNoValue() {
        QVector3D value(7, 7, 7);
        QVERIFY(!valueAt(Track{}, 1, &value));
        QCOMPARE(value, QVector3D(7, 7, 7));
    }

    void singleKeyHoldsEverywhere() {
        const Track t = track(Channel::Position, {{10, {1, 2, 3}, Ease::Smooth}});
        for (double f : {-100.0, 0.0, 9.5, 10.0, 10.25, 1e6})
            QCOMPARE(at(t, f), QVector3D(1, 2, 3));
    }

    void clampsOutsideAndExactAtKeys() {
        for (Ease ease : allEases) {
            const Track t = track(Channel::Position, {{10, {1, 2, 3}, ease}, {20, {5, -6, 7.25f}, ease},
                                                      {40, {0.1f, 0.2f, 0.3f}, ease}});
            QCOMPARE(at(t, -5), QVector3D(1, 2, 3));
            QCOMPARE(at(t, 9.999), QVector3D(1, 2, 3));
            QCOMPARE(at(t, 10), QVector3D(1, 2, 3));
            QCOMPARE(at(t, 20), QVector3D(5, -6, 7.25f));
            QCOMPARE(at(t, 40), QVector3D(0.1f, 0.2f, 0.3f));
            QCOMPARE(at(t, 40.001), QVector3D(0.1f, 0.2f, 0.3f));
            QCOMPARE(at(t, 1e9), QVector3D(0.1f, 0.2f, 0.3f));
        }
    }

    void constantHolds() {
        const Track t = track(Channel::Position, {{1, {0, 0, 0}, Ease::Constant}, {11, {10, 20, 30}, Ease::Linear}});
        QCOMPARE(at(t, 1.5), QVector3D(0, 0, 0));
        QCOMPARE(at(t, 10.999), QVector3D(0, 0, 0));
        QCOMPARE(at(t, 11), QVector3D(10, 20, 30));
    }

    void linearIsStraightIncludingFractions() {
        const Track t = track(Channel::Position, {{1, {0, 10, -4}, Ease::Linear}, {11, {10, 0, 6}, Ease::Smooth}});
        COMPARE_VECTOR(at(t, 6), QVector3D(5, 5, 1));
        COMPARE_VECTOR(at(t, 1.25), QVector3D(0.25f, 9.75f, -3.75f));
        COMPARE_VECTOR(at(t, 3.5), QVector3D(2.5f, 7.5f, -1.5f));
    }

    void easeBelongsToTheEarlierKey() {
        // The second segment is linear because its first key says so, whatever
        // the first key's ease.
        const Track t = track(Channel::Metallic, {{0, {0, 0, 0}, Ease::Constant}, {10, {1, 0, 0}, Ease::Linear},
                                                  {20, {0, 0, 0}, Ease::Smooth}});
        QCOMPARE(at(t, 5).x(), 0.0f);
        QCOMPARE(at(t, 12.5).x(), 0.75f);
    }

    void smoothIsSymmetricAndNeverOvershoots() {
        const Track t = track(Channel::Position, {{0, {0, 100, -3}, Ease::Smooth}, {10, {1, -100, 5}, Ease::Linear}});
        COMPARE_VECTOR(at(t, 5), QVector3D(0.5f, 0, 1));
        // A quarter of the way along, smoothstep gives 0.15625.
        COMPARE_VECTOR(at(t, 2.5), QVector3D(0.15625f, 100 - 200 * 0.15625f, -3 + 8 * 0.15625f));
        QVector3D previous = at(t, 0);
        for (int i = 1; i <= 1000; ++i) {
            const QVector3D v = at(t, i / 100.0);
            QVERIFY2(v.x() >= 0 && v.x() <= 1, qPrintable(str(v)));
            QVERIFY2(v.y() >= -100 && v.y() <= 100, qPrintable(str(v)));
            QVERIFY2(v.z() >= -3 && v.z() <= 5, qPrintable(str(v)));
            // Monotone, so it never turns back either.
            QVERIFY(v.x() >= previous.x() && v.y() <= previous.y() && v.z() >= previous.z());
            previous = v;
        }
    }

    void smoothHasZeroSlopeAtBothKeys() {
        const Track t = track(Channel::Strength, {{0, {0, 0, 0}, Ease::Smooth}, {10, {10, 0, 0}, Ease::Smooth}});
        // Linear would move 1 per frame; an ease in and out moves almost
        // nothing right next to either key, and fastest in the middle.
        const double h = 0.01;
        const double startSlope = (at(t, h).x() - at(t, 0).x()) / h;
        const double endSlope = (at(t, 10).x() - at(t, 10 - h).x()) / h;
        const double middleSlope = (at(t, 5 + h).x() - at(t, 5 - h).x()) / (2 * h);
        QVERIFY2(std::abs(startSlope) < 0.02, qPrintable(QString::number(startSlope)));
        QVERIFY2(std::abs(endSlope) < 0.02, qPrintable(QString::number(endSlope)));
        QVERIFY2(std::abs(middleSlope - 1.5) < 0.01, qPrintable(QString::number(middleSlope)));
    }

    void rotationIsNeverWrapped() {
        const Track t = track(Channel::Rotation, {{1, {0, 0, 0}, Ease::Linear}, {25, {0, 720, 0}, Ease::Linear}});
        COMPARE_VECTOR(at(t, 13), QVector3D(0, 360, 0));
        COMPARE_VECTOR(at(t, 7), QVector3D(0, 180, 0));
        QCOMPARE(at(t, 25), QVector3D(0, 720, 0));
    }

    void visibleAlwaysSteps() {
        for (Ease ease : allEases) {
            const Track t = track(Channel::Visible, {{5, {1, 0, 0}, ease}, {10, {0, 0, 0}, ease}, {20, {1, 0, 0}, ease}});
            QCOMPARE(at(t, 0).x(), 1.0f);
            QCOMPARE(at(t, 5).x(), 1.0f);
            QCOMPARE(at(t, 9.99).x(), 1.0f);
            QCOMPARE(at(t, 10).x(), 0.0f);
            QCOMPARE(at(t, 19.5).x(), 0.0f);
            QCOMPARE(at(t, 20).x(), 1.0f);
            QCOMPARE(at(t, 500).x(), 1.0f);
        }
    }

    void colorInterpolatesPerComponent() {
        const Track t = track(Channel::Color, {{0, {1, 0, 0.5f}, Ease::Linear}, {4, {0, 1, 0.5f}, Ease::Linear}});
        COMPARE_VECTOR(at(t, 1), QVector3D(0.75f, 0.25f, 0.5f));
    }

    void notANumberFrameShowsTheFirstKey() {
        const Track t = track(Channel::Position, {{3, {1, 1, 1}, Ease::Linear}, {9, {2, 2, 2}, Ease::Linear}});
        QCOMPARE(at(t, std::numeric_limits<double>::quiet_NaN()), QVector3D(1, 1, 1));
        QCOMPARE(at(t, -std::numeric_limits<double>::infinity()), QVector3D(1, 1, 1));
        QCOMPARE(at(t, std::numeric_limits<double>::infinity()), QVector3D(2, 2, 2));
    }

    // --- Poses ----------------------------------------------------------------

    void channelValuesRoundTrip() {
        Pose pose;
        pose.color = QColor::fromRgbF(0.2f, 0.4f, 0.6f);
        const QVector3D values[] = {{1, -2, 3}, {10, 370, -45}, {2, 0.5f, 1}, {0.25f, 0.5f, 0.75f}, {0.3f, 0, 0},
                                    {0.9f, 0, 0}, {4, 0, 0}, {250, 0, 0}, {35, 0, 0}, {0, 0, 0}};
        for (int i = 0; i < 10; ++i) {
            const Channel c = allChannels[i];
            setChannelValue(&pose, c, values[i]);
            // QColor keeps 16 bits a component.
            QVERIFY2(near(channelValue(pose, c), values[i], c == Channel::Color ? 2.0f / 65535 : 0),
                     qPrintable(channelName(c) + " " + str(channelValue(pose, c))));
        }
        QCOMPARE(pose.position, QVector3D(1, -2, 3));
        QCOMPARE(pose.rotation, QVector3D(10, 370, -45));
        QCOMPARE(pose.scale, QVector3D(2, 0.5f, 1));
        QCOMPARE(pose.metallic, 0.3f);
        QCOMPARE(pose.roughness, 0.9f);
        QCOMPARE(pose.emission, 4.0f);
        QCOMPARE(pose.strength, 250.0f);
        QCOMPARE(pose.fieldOfView, 35.0f);
        QCOMPARE(pose.visible, false);
        QCOMPARE(channelValue(pose, Channel::Visible), QVector3D(0, 0, 0));
        setChannelValue(&pose, Channel::Visible, {1, 0, 0});
        QCOMPARE(pose.visible, true);
        QCOMPARE(channelValue(pose, Channel::Visible), QVector3D(1, 0, 0));
        // A one-number channel reads with y and z zero.
        QCOMPARE(channelValue(pose, Channel::Strength), QVector3D(250, 0, 0));
    }

    void visibleThresholdIsAHalf() {
        Pose pose;
        setChannelValue(&pose, Channel::Visible, {0.49f, 0, 0});
        QVERIFY(!pose.visible);
        setChannelValue(&pose, Channel::Visible, {0.5f, 0, 0});
        QVERIFY(pose.visible);
    }

    void colorIsClampedAndKeepsAlpha() {
        Pose pose;
        pose.color = QColor::fromRgbF(0.1f, 0.1f, 0.1f, 0.5f);
        setChannelValue(&pose, Channel::Color, {1.5f, -0.25f, 0.5f});
        QVERIFY(pose.color.isValid());
        QCOMPARE(pose.color.spec(), QColor::Rgb);
        QVERIFY(near(channelValue(pose, Channel::Color), {1, 0, 0.5f}, 2.0f / 65535));
        QVERIFY(std::abs(pose.color.alphaF() - 0.5f) < 1e-4f);
    }

    void invalidColorReadsAsBlackAndWritesOpaque() {
        Pose pose;
        QVERIFY(!pose.color.isValid());
        QCOMPARE(channelValue(pose, Channel::Color), QVector3D(0, 0, 0));
        setChannelValue(&pose, Channel::Color, {0, 1, 0});
        QVERIFY(pose.color.isValid());
        QCOMPARE(pose.color.alphaF(), 1.0f);
    }

    void posedLeavesUnkeyedChannelsExactly() {
        Pose rest;
        rest.position = {1.1f, 2.2f, 3.3f};
        rest.rotation = {10, 20, 30};
        rest.scale = {0.3f, 0.7f, 1.9f};
        rest.color = QColor::fromRgbF(0.123456f, 0.654321f, 0.333333f, 0.77f);
        rest.metallic = 0.37f;
        rest.roughness = 0.11f;
        rest.emission = 1.7f;
        rest.strength = 3.3f;
        rest.fieldOfView = 61;
        rest.visible = false;
        const Pose shown = posed(rest, {}, 50);
        QCOMPARE(shown.position, rest.position);
        QCOMPARE(shown.rotation, rest.rotation);
        QCOMPARE(shown.scale, rest.scale);
        QCOMPARE(shown.color, rest.color);
        QCOMPARE(shown.metallic, rest.metallic);
        QCOMPARE(shown.roughness, rest.roughness);
        QCOMPARE(shown.emission, rest.emission);
        QCOMPARE(shown.strength, rest.strength);
        QCOMPARE(shown.fieldOfView, rest.fieldOfView);
        QCOMPARE(shown.visible, rest.visible);

        // Keying one channel touches that one only.
        const Pose moved = posed(rest, {track(Channel::Position, {{1, {5, 5, 5}, Ease::Linear}})}, 50);
        QCOMPARE(moved.position, QVector3D(5, 5, 5));
        QCOMPARE(moved.color, rest.color);
        QCOMPARE(moved.rotation, rest.rotation);
        QCOMPARE(moved.metallic, rest.metallic);
    }

    void posedTakesEveryTrack() {
        const QVector<Track> tracks = {
            track(Channel::Position, {{0, {0, 0, 0}, Ease::Linear}, {10, {10, 0, 0}, Ease::Linear}}),
            track(Channel::Rotation, {{0, {0, 0, 0}, Ease::Linear}, {10, {0, 90, 0}, Ease::Linear}}),
            track(Channel::Color, {{0, {0, 0, 0}, Ease::Linear}, {10, {1, 1, 1}, Ease::Linear}}),
            track(Channel::Roughness, {{0, {1, 0, 0}, Ease::Constant}, {10, {0, 0, 0}, Ease::Linear}}),
            track(Channel::Visible, {{0, {1, 0, 0}, Ease::Linear}, {5, {0, 0, 0}, Ease::Linear}}),
        };
        Pose rest;
        rest.fieldOfView = 42;
        const Pose shown = posed(rest, tracks, 5);
        COMPARE_VECTOR(shown.position, QVector3D(5, 0, 0));
        COMPARE_VECTOR(shown.rotation, QVector3D(0, 45, 0));
        QVERIFY(near(channelValue(shown, Channel::Color), {0.5f, 0.5f, 0.5f}, 2.0f / 65535));
        QCOMPARE(shown.roughness, 1.0f);
        QCOMPARE(shown.visible, false);
        QCOMPARE(shown.fieldOfView, 42.0f);
        QCOMPARE(shown.scale, QVector3D(1, 1, 1));
        QCOMPARE(posed(rest, tracks, 4.9).visible, true);
    }

    void posedClampsColor() {
        // Keys typed outside 0..1 still show a plain colour.
        const QVector<Track> tracks = {track(Channel::Color, {{0, {2, -1, 0.5f}, Ease::Linear}})};
        const Pose shown = posed(Pose{}, tracks, 0);
        QVERIFY(shown.color.isValid());
        QVERIFY(near(channelValue(shown, Channel::Color), {1, 0, 0.5f}, 2.0f / 65535));
    }

    // --- Key editing ------------------------------------------------------------

    void setKeyInsertsSortedAndReplaces() {
        QVector<Track> tracks;
        QVERIFY(setKey(&tracks, Channel::Position, 20, {2, 0, 0}));
        QVERIFY(setKey(&tracks, Channel::Position, 5, {1, 0, 0}, Ease::Linear));
        QVERIFY(setKey(&tracks, Channel::Position, 40, {3, 0, 0}));
        QVERIFY(setKey(&tracks, Channel::Position, 30, {4, 0, 0}));
        QCOMPARE(tracks.size(), 1);
        QCOMPARE(tracks[0].keys.size(), 4);
        QCOMPARE(keyFrames(tracks), QVector<int>({5, 20, 30, 40}));
        QCOMPARE(tracks[0].keys[0].ease, Ease::Linear);
        QCOMPARE(tracks[0].keys[1].ease, Ease::Smooth);

        // Same frame: replaced, not added.
        QVERIFY(setKey(&tracks, Channel::Position, 20, {9, 9, 9}));
        QCOMPARE(tracks[0].keys.size(), 4);
        QCOMPARE(tracks[0].keys[1].value, QVector3D(9, 9, 9));
        // Identical: no change.
        QVERIFY(!setKey(&tracks, Channel::Position, 20, {9, 9, 9}));
        // A different ease alone is a change.
        QVERIFY(setKey(&tracks, Channel::Position, 20, {9, 9, 9}, Ease::Constant));
        QCOMPARE(broken(tracks), QString());
    }

    void setKeyKeepsTracksInChannelOrder() {
        QVector<Track> tracks;
        setKey(&tracks, Channel::Visible, 1, {1, 0, 0});
        setKey(&tracks, Channel::Position, 1, {});
        setKey(&tracks, Channel::Color, 1, {});
        setKey(&tracks, Channel::Rotation, 1, {});
        QCOMPARE(tracks.size(), 4);
        QCOMPARE(tracks[0].channel, Channel::Position);
        QCOMPARE(tracks[1].channel, Channel::Rotation);
        QCOMPARE(tracks[2].channel, Channel::Color);
        QCOMPARE(tracks[3].channel, Channel::Visible);
    }

    void setKeyNormalizesOneNumberChannels() {
        QVector<Track> tracks;
        QVERIFY(setKey(&tracks, Channel::Metallic, 1, {0.5f, 7, 8}));
        QCOMPARE(tracks[0].keys[0].value, QVector3D(0.5f, 0, 0));
        // The same number with other junk is the same key.
        QVERIFY(!setKey(&tracks, Channel::Metallic, 1, {0.5f, -1, 2}));
        QVERIFY(setKey(&tracks, Channel::Visible, 1, {0.7f, 3, 3}));
        QCOMPARE(trackFor(tracks, Channel::Visible)->keys[0].value, QVector3D(1, 0, 0));
        QVERIFY(setKey(&tracks, Channel::Visible, 2, {0.2f, 0, 0}));
        QCOMPARE(trackFor(tracks, Channel::Visible)->keys[1].value, QVector3D(0, 0, 0));
        // Vector channels keep all three.
        QVERIFY(setKey(&tracks, Channel::Scale, 1, {1, 2, 3}));
        QCOMPARE(trackFor(tracks, Channel::Scale)->keys[0].value, QVector3D(1, 2, 3));
    }

    void setKeyRefusesBadInput() {
        QVector<Track> tracks;
        const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
        QVERIFY(!setKey(&tracks, Channel::Position, Timing::minFrame - 1, {}));
        QVERIFY(!setKey(&tracks, Channel::Position, Timing::maxFrame + 1, {}));
        QVERIFY(!setKey(&tracks, Channel::Position, 1, {nan, 0, 0}));
        QVERIFY(!setKey(&tracks, Channel::Position, 1, {0, inf, 0}));
        QVERIFY(!setKey(&tracks, Channel::Position, 1, {0, 0, -inf}));
        // Even a one-number channel, whose y and z would be dropped.
        QVERIFY(!setKey(&tracks, Channel::Metallic, 1, {0, nan, 0}));
        QVERIFY(tracks.isEmpty());
        QVERIFY(setKey(&tracks, Channel::Position, Timing::minFrame, {}));
        QVERIFY(setKey(&tracks, Channel::Position, Timing::maxFrame, {}));
    }

    void setKeyRefusesPastTheLimit() {
        QVector<Track> tracks;
        for (int f = 0; f < maxKeysPerTrack; ++f)
            QVERIFY(setKey(&tracks, Channel::Strength, f, {float(f), 0, 0}));
        QCOMPARE(tracks[0].keys.size(), maxKeysPerTrack);
        QVERIFY(!setKey(&tracks, Channel::Strength, maxKeysPerTrack, {1, 0, 0}));
        QCOMPARE(tracks[0].keys.size(), maxKeysPerTrack);
        // Replacing a key in a full track is fine, and other tracks have room.
        QVERIFY(setKey(&tracks, Channel::Strength, 5, {-1, 0, 0}));
        QVERIFY(setKey(&tracks, Channel::Emission, maxKeysPerTrack, {1, 0, 0}));
    }

    void removeKeyDropsEmptiedTracks() {
        QVector<Track> tracks;
        setKey(&tracks, Channel::Position, 1, {});
        setKey(&tracks, Channel::Position, 2, {});
        setKey(&tracks, Channel::Scale, 1, {1, 1, 1});
        QVERIFY(!removeKey(&tracks, Channel::Position, 3));
        QVERIFY(!removeKey(&tracks, Channel::Rotation, 1));
        QVERIFY(removeKey(&tracks, Channel::Scale, 1));
        QVERIFY(!trackFor(tracks, Channel::Scale));
        QCOMPARE(tracks.size(), 1);
        QVERIFY(removeKey(&tracks, Channel::Position, 1));
        QCOMPARE(tracks.size(), 1);
        QVERIFY(removeKey(&tracks, Channel::Position, 2));
        QVERIFY(tracks.isEmpty());
    }

    void removeKeysAtTakesEveryChannel() {
        QVector<Track> tracks;
        setKey(&tracks, Channel::Position, 1, {});
        setKey(&tracks, Channel::Position, 5, {});
        setKey(&tracks, Channel::Color, 5, {});
        setKey(&tracks, Channel::Visible, 9, {});
        QVERIFY(removeKeysAt(&tracks, 5));
        QVERIFY(!trackFor(tracks, Channel::Color));
        QCOMPARE(keyFrames(tracks), QVector<int>({1, 9}));
        QVERIFY(!removeKeysAt(&tracks, 5));
        QCOMPARE(broken(tracks), QString());
    }

    void moveKeysAcrossTracks() {
        QVector<Track> tracks;
        setKey(&tracks, Channel::Position, 1, {1, 0, 0});
        setKey(&tracks, Channel::Position, 10, {10, 0, 0}, Ease::Linear);
        setKey(&tracks, Channel::Rotation, 10, {0, 10, 0});
        setKey(&tracks, Channel::Rotation, 30, {0, 30, 0});
        setKey(&tracks, Channel::Scale, 2, {2, 2, 2});
        const QVector<Track> before = tracks;
        QVERIFY(!moveKeys(&tracks, 10, 10));
        QVERIFY(!moveKeys(&tracks, 11, 12));
        QVERIFY(!moveKeys(&tracks, 10, Timing::maxFrame + 1));
        QVERIFY(!moveKeys(&tracks, 10, -1));
        QCOMPARE(tracks, before);

        // Onto 30: rotation's key there is replaced, position gains one.
        QVERIFY(moveKeys(&tracks, 10, 30));
        QVERIFY(!hasKey(tracks, Channel::Position, 10));
        QVERIFY(!hasKey(tracks, Channel::Rotation, 10));
        QCOMPARE(trackFor(tracks, Channel::Position)->keys.last(), (Key{30, {10, 0, 0}, Ease::Linear}));
        QCOMPARE(trackFor(tracks, Channel::Rotation)->keys.size(), 1);
        QCOMPARE(trackFor(tracks, Channel::Rotation)->keys[0].value, QVector3D(0, 10, 0));
        QCOMPARE(trackFor(tracks, Channel::Scale)->keys.size(), 1);
        QCOMPARE(keyFrames(tracks), QVector<int>({1, 2, 30}));
        // Moving back across other keys keeps order.
        QVERIFY(moveKeys(&tracks, 30, 0));
        QCOMPARE(trackFor(tracks, Channel::Position)->keys.first().frame, 0);
        QCOMPARE(broken(tracks), QString());
    }

    void copyKeysAcrossTracks() {
        QVector<Track> tracks;
        setKey(&tracks, Channel::Position, 1, {1, 0, 0});
        setKey(&tracks, Channel::Color, 1, {0.5f, 0.5f, 0.5f}, Ease::Constant);
        setKey(&tracks, Channel::Color, 20, {1, 1, 1});
        QVERIFY(!copyKeys(&tracks, 1, 1));
        QVERIFY(!copyKeys(&tracks, 2, 3));
        QVERIFY(!copyKeys(&tracks, 1, Timing::maxFrame + 1));
        QVERIFY(copyKeys(&tracks, 1, 20));
        QVERIFY(hasKey(tracks, Channel::Position, 1));
        QVERIFY(hasKey(tracks, Channel::Position, 20));
        QCOMPARE(trackFor(tracks, Channel::Color)->keys[1], (Key{20, {0.5f, 0.5f, 0.5f}, Ease::Constant}));
        // The same copy again changes nothing.
        QVERIFY(!copyKeys(&tracks, 1, 20));
        QCOMPARE(broken(tracks), QString());
    }

    void copyIntoAFullTrackChangesNothing() {
        QVector<Track> tracks;
        for (int f = 0; f < maxKeysPerTrack; ++f)
            setKey(&tracks, Channel::Emission, f, {});
        setKey(&tracks, Channel::Position, 3, {});
        const QVector<Track> before = tracks;
        QVERIFY(!copyKeys(&tracks, 3, maxKeysPerTrack + 5));
        QCOMPARE(tracks, before);
        // Moving never grows a track, so it is allowed.
        QVERIFY(moveKeys(&tracks, 3, maxKeysPerTrack + 5));
        QCOMPARE(trackFor(tracks, Channel::Emission)->keys.size(), maxKeysPerTrack);
    }

    void setEaseOnEveryTrackAtAFrame() {
        QVector<Track> tracks;
        setKey(&tracks, Channel::Position, 1, {}, Ease::Smooth);
        setKey(&tracks, Channel::Scale, 1, {}, Ease::Linear);
        setKey(&tracks, Channel::Scale, 2, {}, Ease::Smooth);
        QVERIFY(setEase(&tracks, 1, Ease::Constant));
        QCOMPARE(tracks[0].keys[0].ease, Ease::Constant);
        QCOMPARE(tracks[1].keys[0].ease, Ease::Constant);
        QCOMPARE(tracks[1].keys[1].ease, Ease::Smooth);
        QVERIFY(!setEase(&tracks, 1, Ease::Constant));
        QVERIFY(!setEase(&tracks, 7, Ease::Linear));
    }

    void queries() {
        QVector<Track> tracks;
        QVERIFY(!trackFor(tracks, Channel::Position));
        QVERIFY(keyFrames(tracks).isEmpty());
        QCOMPARE(nextKeyFrame(tracks, 0), -1);
        QCOMPARE(previousKeyFrame(tracks, 100), -1);
        setKey(&tracks, Channel::Position, 10, {});
        setKey(&tracks, Channel::Position, 30, {});
        setKey(&tracks, Channel::Rotation, 20, {});
        setKey(&tracks, Channel::Rotation, 30, {});
        setKey(&tracks, Channel::Visible, 0, {});
        QVERIFY(hasKey(tracks, Channel::Rotation, 20));
        QVERIFY(!hasKey(tracks, Channel::Position, 20));
        QVERIFY(!hasKey(tracks, Channel::Scale, 20));
        QCOMPARE(trackFor(tracks, Channel::Rotation)->keys.size(), 2);
        QCOMPARE(keyFrames(tracks), QVector<int>({0, 10, 20, 30}));
        QCOMPARE(nextKeyFrame(tracks, -5), 0);
        QCOMPARE(nextKeyFrame(tracks, 0), 10);
        QCOMPARE(nextKeyFrame(tracks, 10), 20);
        QCOMPARE(nextKeyFrame(tracks, 15), 20);
        QCOMPARE(nextKeyFrame(tracks, 30), -1);
        QCOMPARE(previousKeyFrame(tracks, 31), 30);
        QCOMPARE(previousKeyFrame(tracks, 30), 20);
        QCOMPARE(previousKeyFrame(tracks, 11), 10);
        QCOMPARE(previousKeyFrame(tracks, 10), 0);
        QCOMPARE(previousKeyFrame(tracks, 0), -1);
    }

    // Random edits, checked after every one against the invariants.
    void randomEditsKeepTracksWellFormed() {
        const quint32 seed = 20261212;
        QRandomGenerator random(seed);
        QVector<Track> tracks;
        for (int step = 0; step < 20000; ++step) {
            const Channel channel = allChannels[random.bounded(10)];
            const int frame = random.bounded(-2, 40);
            const int other = random.bounded(-2, 40);
            const Ease ease = allEases[random.bounded(int(std::size(allEases)))];
            const QVector3D value(random.bounded(10), random.bounded(10), random.bounded(10));
            const QVector<Track> before = tracks;
            bool changed = false;
            switch (random.bounded(7)) {
            case 0:
            case 1:
                changed = setKey(&tracks, channel, frame, value, ease);
                break;
            case 2:
                changed = removeKey(&tracks, channel, frame);
                break;
            case 3:
                changed = removeKeysAt(&tracks, frame);
                break;
            case 4:
                changed = moveKeys(&tracks, frame, other);
                break;
            case 5:
                changed = copyKeys(&tracks, frame, other);
                break;
            case 6:
                changed = setEase(&tracks, frame, ease);
                break;
            }
            const QString problem = broken(tracks);
            QVERIFY2(problem.isEmpty(), qPrintable(QString("seed %1 step %2: %3").arg(seed).arg(step).arg(problem)));
            // "Changed" is honest both ways.
            QVERIFY2(changed == (tracks != before), qPrintable(QString("seed %1 step %2").arg(seed).arg(step)));
            for (const Track &t : tracks)
                for (const Key &k : t.keys)
                    QVERIFY(k.frame >= Timing::minFrame && k.frame <= Timing::maxFrame);
        }
    }

    void evaluationIsBinarySearchFast() {
        Track t{Channel::Position, {}};
        t.keys.reserve(maxKeysPerTrack);
        for (int f = 0; f < maxKeysPerTrack; ++f)
            t.keys << Key{f * 3, {float(f), float(-f), 0}, allEases[f % 3]};
        QElapsedTimer timer;
        timer.start();
        double sum = 0;
        QVector3D value;
        for (int i = 0; i < 100000; ++i) {
            valueAt(t, (i * 7919) % (maxKeysPerTrack * 3) + 0.5, &value);
            sum += value.x();
        }
        const qint64 elapsed = timer.elapsed();
        QVERIFY(sum > 0);
        // A scan would be some 5 * 10^8 steps, near a second; a binary search is
        // about 14 per call, a few milliseconds.
        QVERIFY2(elapsed < 200, qPrintable(QString("%1 ms").arg(elapsed)));
    }

    // --- Timing -------------------------------------------------------------------

    void framesAndSeconds() {
        const Timing timing{10, 100, 24};
        QCOMPARE(frameAtTime(timing, 0), 10.0);
        QCOMPARE(frameAtTime(timing, 1), 34.0);
        QCOMPARE(frameAtTime(timing, 0.5), 22.0);
        QCOMPARE(timeAtFrame(timing, 10), 0.0);
        QCOMPARE(timeAtFrame(timing, 34), 1.0);
        QCOMPARE(timeAtFrame(timing, 4), -0.25);
        for (double f : {10.0, 11.5, 57.25, 100.0})
            QVERIFY(std::abs(frameAtTime(timing, timeAtFrame(timing, f)) - f) < 1e-9);
        // An fps below 1 counts as 1 rather than dividing by nothing.
        const Timing broken{1, 10, 0};
        QCOMPARE(timeAtFrame(broken, 3), 2.0);
        QCOMPARE(frameAtTime(broken, 2), 3.0);
    }

    void frameCounts() {
        QCOMPARE(frameCount(Timing{}), 120);
        QCOMPARE(frameCount(Timing{5, 5, 24}), 1);
        QCOMPARE(frameCount(Timing{0, 100000, 24}), 100001);
        QCOMPARE(frameCount(Timing{10, 3, 24}), 1);
        QCOMPARE(frameCount(Timing{std::numeric_limits<int>::max(), std::numeric_limits<int>::min(), 24}), 1);
        QCOMPARE(frameCount(Timing{std::numeric_limits<int>::min(), std::numeric_limits<int>::max(), 24}),
                 std::numeric_limits<int>::max());
    }

    void clampedTiming() {
        QCOMPARE(clamped(Timing{}), Timing{});
        QCOMPARE(clamped(Timing{-5, 200000, 0}), (Timing{0, 100000, 1}));
        QCOMPARE(clamped(Timing{1, 10, 500}).fps, 120);
        // A last frame before the first is moved up to it.
        QCOMPARE(clamped(Timing{50, 20, 24}), (Timing{50, 50, 24}));
        QCOMPARE(clamped(Timing{200000, -3, 24}), (Timing{100000, 100000, 24}));
    }
};

QTEST_MAIN(AnimationTests)
#include "animation_tests.moc"
