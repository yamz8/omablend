// Keyframe animation on its own: what a track's value is at any frame, how a
// pose takes the values of its tracks, the names channels and eases go by in
// files, and the key edits, which must always leave tracks sorted, one key
// per frame and none empty. Also the frame and time arithmetic of a Timing.
//
// Nothing here needs a scene or a window.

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
                         Ease::Overshoot, Ease::Bounce};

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
            Ease back = Ease::Constant;
            QVERIFY(easeFromName(easeName(e), &back));
            QCOMPARE(back, e);
            seen << easeName(e);
        }
        QCOMPARE(seen, QStringList({"constant", "linear", "smooth", "through", "easeIn", "easeOut", "overshoot", "bounce"}));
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
            const Ease ease = allEases[random.bounded(8)];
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
