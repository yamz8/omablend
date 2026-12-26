#pragma once

#include <QImage>
#include <QString>
#include <array>
#include <memory>
#include <vector>

// The picture a scene is matched with (see match.h): where its edges are, how
// strong, and which way they run, at several sizes, so that an edge is found
// from far off in a small copy and to a tenth of a pixel in the picture itself.
namespace Match {

// An edge met along a line, so many pixels from where the line starts.
struct Peak {
    float at = 0, strength = 0;
};

// The slopes of an image of up to three channels.
class Relief {
public:
    // Values from 0 to 1, three a pixel. `least` is the faintest edge that
    // counts; 0 has it found from how rough the picture is. `channels`: how many
    // of the three have anything in them.
    Relief(std::vector<float> values, const QSize &size, float least, int channels = 3);

    struct Level {
        int scale = 1; // Pixels of the picture to one of this.
        int wide = 0, high = 0;
        float least = 0;
        int channels = 3;
        // Across and down for each channel, and to the nearest edge of about each
        // direction, in the picture's pixels, none at scale 1. In small whole
        // numbers, as a fit holds these for every picture all the time.
        std::vector<qint16> slopes;
        std::array<std::vector<quint16>, 8> far;
        static constexpr float slope = 0.5f / 32767, away = 1 / 16.0f;
    };
    const std::vector<Level> &levels() const { return m_levels; }
    // The one of that scale, or the coarsest there is.
    const Level &level(int scale) const;

    // The edges that cross the line from (x, y) along (nx, ny), square to it
    // or nearly, up to `reach` pixels to each side. At most `most`.
    int peaks(int scale, double x, double y, double nx, double ny, double reach, Peak *found, int most) const;
    // How far the nearest edge of the direction is, `most` where it is farther.
    float away(int scale, double x, double y, double nx, double ny, float most) const;

private:
    std::vector<Level> m_levels;
};

struct Picture {
    // As it is matched: one larger than mostMatched is made smaller, as its
    // edges are soft over many pixels, which tells no more and takes a lot of
    // memory. Pins are in pixels of the file, `whole` in size.
    QImage image;
    QSize whole;
    double smaller = 1; // Pixels of `image` to one of the file.
    std::unique_ptr<Relief> colours;
    // Only for a picture that shows what is nothing: by being clear there, or
    // one plain colour all round. Then what its things cover, 0 to 1.
    enum Ground { Full, Clear, Plain };
    Ground ground = Full;
    std::vector<float> cover;
    std::unique_ptr<Relief> outline;

    QSize size() const { return image.size(); }
    // False with *error a sentence.
    bool read(const QString &path, QString *error);
    bool take(const QImage &picture, QString *error);
    // Its colours in so many even patches across and down, three a patch.
    std::vector<float> patches(int across, int down) const;
    // Lets go of what is nothing, for a scene that fills the picture.
    void fill();
};

constexpr int leastPicture = 64, mostPicture = 8192, mostMatched = 2560;

} // namespace Match
