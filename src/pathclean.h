#pragma once

#include <QSize>
#include <functional>
#include <memory>
#include <vector>

#include "pathparts.h"

// Cleaning the grain of a traced picture with Open Image Denoise. Getting it
// ready takes longer than cleaning a small picture does, so one of these is
// kept for as long as pictures of the same size keep coming.
namespace PathTrace::parts {

class Cleaner {
public:
    // On so many threads at most, 0 for as many as it likes.
    explicit Cleaner(int threads = 0);
    ~Cleaner();
    Cleaner(const Cleaner &) = delete;
    Cleaner &operator=(const Cleaner &) = delete;

    static bool available();
    // Puts light without its grain in its place. quick is a little rougher in
    // about half the time, for a picture that is soon replaced. False, with
    // light as it was, when it can't or when stopped said to stop.
    bool clean(std::vector<V3> &light, const std::vector<V3> &albedo, const std::vector<V3> &normal, const QSize &size, bool quick,
               const std::function<bool()> &stopped);

    // The same once, for a large picture: in light itself rather than in copies,
    // and a part at a time where it would take more than so many megabytes.
    static bool cleanWithin(int megabytes, std::vector<V3> &light, const std::vector<V3> &albedo, const std::vector<V3> &normal, const QSize &size);

    // Lets go of what it works in, hundreds of megabytes for a large picture,
    // until there is one to clean again.
    void rest();

private:
    struct Inside;
    std::unique_ptr<Inside> m;
};

} // namespace PathTrace::parts
