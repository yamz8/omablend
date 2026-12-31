#pragma once

#include <QImage>
#include <QString>
#include <QStringList>

// The images a scene names: where they are and how they are read. A scene
// names an image by a path, stored relative to the scene file where it can
// be and resolved from the scene's folder, or by "builtin:<name>" for a
// pattern made in code (see builtinimages.h). Only local files are taken:
// anything with a scheme ("https:", "file:", "qrc:") or a ":/" resource
// path is refused, so a scene can't reach out to the network or into the
// program's own resources. In memory a scene holds absolute paths (and
// builtin names), so Save As to another folder only has to write them
// relative to the new one.

namespace sceneimage {

// The prefix that names a pattern made in code.
inline const QString builtinPrefix = QStringLiteral("builtin:");
// The prefix of a picture kept in memory (see keep). Not a file, and not a
// name a scene file may use.
inline const QString memoryPrefix = QStringLiteral("memory:");

// The largest image read, in pixels on a side; one larger is refused as
// too large rather than taking the memory it would. One larger than
// maxUploadSide is scaled down to it before it is drawn.
constexpr int maxSide = 16384;
constexpr int maxUploadSide = 4096;
// And the largest file, in bytes.
constexpr qint64 maxFileBytes = 256ll * 1024 * 1024;

bool isBuiltin(const QString &path);
bool isMemory(const QString &path);
// Keeps an image for load() to return, under a new "memory:" name, so a
// picture made in this process can be handed to a material without a file.
// release drops it; a later load is missing. Two calls never share a name.
QString keep(const QImage &image);
void release(const QString &name);
// The builtin's name, "wood" for "builtin:wood", or empty for a path.
QString builtinName(const QString &path);

// Why a path can't name an image, or empty when it can: blank, a URL or a
// resource path, or a builtin that doesn't exist.
QString refusal(const QString &path);

// The path as an absolute one, from the scene's folder when it is relative.
// A builtin, or a path that is empty, is returned as it is.
QString absolute(const QString &path, const QString &folder);
// The path as the file stores it: relative to the scene's folder when the
// image is inside it or at most two folders up, absolute otherwise, with
// forward slashes. A builtin is returned as it is; with no folder (a scene
// not saved yet) the path is kept absolute.
QString relative(const QString &path, const QString &folder);

// How reading an image went.
enum class Status { Ok, Missing, Unreadable, TooLarge };
// "missing", "unreadable", "too large".
QString statusName(Status status);

// Whether the image at an absolute path, or a builtin, can be read, without
// decoding it: a missing file, one too large, or one that isn't an image
// says so. Builtins are always there.
Status probe(const QString &path);

// The image, decoded once and kept for the run (keyed by path, size and
// modification time, so a changed file is read again), scaled down to
// maxUploadSide, as 32-bit RGBA. A builtin is made at its own size. A null
// image with *status saying why when it can't be had.
QImage load(const QString &path, Status *status = nullptr);
// Whether a picture has parts that aren't there, and how: Cut where nearly all
// of it is either there or not, as a leaf's or a fence's, whatever its edges
// are softened by, and Soft where much is in between, as smoke or a shadow.
// Of a grey one it is black that isn't there. None for one that can't be read.
enum class Clear { None, Cut, Soft };
Clear clearParts(const QString &path, bool grey = false);
// The same of pixels at hand.
Clear clearOf(const QImage &pixels, bool grey = false);
// The image with the colours beside its clear parts carried on into them. What
// colour a file has where nothing is to be seen is chance, black most often,
// and it would show as a dark rim round what is there, as a picture drawn
// larger or smaller mixes neighbours.
QImage spread(const QString &path, Status *status = nullptr);
// The colours with one channel of another image, 0 red and 3 its alpha, as their
// alpha, as large as the larger of the two; white where there are no colours.
// Null where there is nothing to say what is clear.
QImage withAlpha(const QImage &color, const QImage &clear, int channel);
// How large the image is, the right way up, without decoding it: empty for
// one that can't be read. Remembered until the file changes.
QSize sizeOf(const QString &path);
// Says that the file at one path has just been copied to another, so that
// what was decoded of it serves for both.
void copied(const QString &from, const QString &to);

} // namespace sceneimage
