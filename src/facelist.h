#pragma once

#include <QVector>

#include <algorithm>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <utility>

// One polygon of a FaceList: its vertex numbers, looked at where they lie. It
// is good for as long as the list isn't changed, as a reference would be.
// Where a face must outlive that, or be worked on, it turns into a QVector.
class Face {
public:
    using value_type = int;
    using const_iterator = const int *;

    Face() = default;
    Face(const int *corners, qsizetype count) : m_corners(corners), m_count(count) {}
    Face(const QVector<int> &corners) : m_corners(corners.constData()), m_count(corners.size()) {}

    qsizetype size() const { return m_count; }
    bool isEmpty() const { return m_count == 0; }
    int operator[](qsizetype corner) const { return m_corners[corner]; }
    int at(qsizetype corner) const { return m_corners[corner]; }
    int first() const { return m_corners[0]; }
    int last() const { return m_corners[m_count - 1]; }
    const int *begin() const { return m_corners; }
    const int *end() const { return m_corners + m_count; }
    const int *cbegin() const { return begin(); }
    const int *cend() const { return end(); }
    const int *constData() const { return m_corners; }
    qsizetype indexOf(int vertex) const {
        const int *found = std::find(begin(), end(), vertex);
        return found == end() ? -1 : found - begin();
    }
    bool contains(int vertex) const { return indexOf(vertex) >= 0; }

    QVector<int> toVector() const { return QVector<int>(begin(), end()); }
    operator QVector<int>() const { return toVector(); }

    friend bool operator==(const Face &a, const Face &b) {
        return a.m_count == b.m_count && (a.m_corners == b.m_corners || std::equal(a.begin(), a.end(), b.begin()));
    }
    friend bool operator!=(const Face &a, const Face &b) { return !(a == b); }
    friend bool operator==(const Face &a, const QVector<int> &b) { return a == Face(b); }
    friend bool operator==(const QVector<int> &a, const Face &b) { return Face(a) == b; }

private:
    const int *m_corners = nullptr;
    qsizetype m_count = 0;
};

// A mesh's polygons, all their corners in one array and, for each face, where
// its own begin and how many there are. A list of lists would take a piece of
// memory for every face, and a million of those are slow to make, to walk and
// to let go. The arrays are implicitly shared, so a copy costs nothing until
// one of the two is changed, and comparing a list with its copy is instant.
class FaceList {
public:
    // A face of a list being changed: read as a Face, and given new corners
    // by assignment. A face that grows is put at the end of the array and its
    // old place left unused, so changing every face stays quick.
    class Ref : public Face {
    public:
        Ref(FaceList *list, qsizetype face) : Face(list->at(face)), m_list(list), m_face(face) {}
        Ref(const Ref &) = default;
        Ref &operator=(const Face &corners) {
            m_list->replace(m_face, corners);
            static_cast<Face &>(*this) = m_list->at(m_face);
            return *this;
        }
        Ref &operator=(const Ref &other) { return *this = static_cast<const Face &>(other); }
        Ref &operator=(const QVector<int> &corners) { return *this = Face(corners); }

    private:
        FaceList *m_list;
        qsizetype m_face;
    };
    class const_iterator {
    public:
        using iterator_category = std::input_iterator_tag;
        using value_type = Face;
        using difference_type = qsizetype;
        using pointer = const Face *;
        using reference = Face;
        const_iterator(const FaceList *list, qsizetype face) : m_list(list), m_face(face) {}
        Face operator*() const { return m_list->at(m_face); }
        const_iterator &operator++() {
            ++m_face;
            return *this;
        }
        bool operator==(const const_iterator &other) const { return m_face == other.m_face; }
        bool operator!=(const const_iterator &other) const { return m_face != other.m_face; }

    private:
        const FaceList *m_list;
        qsizetype m_face;
    };

    FaceList() = default;
    FaceList(std::initializer_list<QVector<int>> faces) {
        for (const QVector<int> &face : faces)
            append(face);
    }
    FaceList(const QVector<QVector<int>> &faces) {
        reserve(faces.size());
        for (const QVector<int> &face : faces)
            append(face);
    }

    qsizetype size() const { return m_places.size(); }
    bool isEmpty() const { return m_places.isEmpty(); }
    // How many corners the faces have in all.
    qsizetype cornerCount() const {
        qsizetype count = 0;
        for (const Place &place : m_places)
            count += place.count;
        return count;
    }
    Face at(qsizetype face) const {
        const Place &place = m_places.at(face);
        return {m_corners.constData() + place.start, place.count};
    }
    Face operator[](qsizetype face) const { return at(face); }
    Ref operator[](qsizetype face) { return {this, face}; }
    Face value(qsizetype face) const { return face >= 0 && face < size() ? at(face) : Face(); }
    Face first() const { return at(0); }
    Face last() const { return at(size() - 1); }
    const_iterator begin() const { return {this, 0}; }
    const_iterator end() const { return {this, size()}; }
    const_iterator cbegin() const { return begin(); }
    const_iterator cend() const { return end(); }

    void reserve(qsizetype faces, qsizetype corners = 0) {
        m_places.reserve(faces);
        m_corners.reserve(corners > 0 ? corners : faces * 4);
    }
    void clear() {
        m_places.clear();
        m_corners.clear();
    }
    void removeLast() { m_places.removeLast(); }
    // The count faces from first on, or as many as there are.
    FaceList mid(qsizetype first, qsizetype count) const {
        FaceList part;
        part.m_corners = m_corners;
        part.m_places = m_places.mid(first, count);
        return part;
    }
    void append(const Face &face) {
        const Place place{int(m_corners.size()), int(face.size())};
        // A face of this very list is copied out first, as its array can move
        // when it grows.
        const int *own = m_corners.constData();
        if (std::less_equal<const int *>()(own, face.begin()) && std::less<const int *>()(face.begin(), own + m_corners.size())) {
            const QVector<int> copy = face;
            write(place.start, copy);
        } else {
            write(place.start, face);
        }
        m_places.append(place);
    }
    FaceList &operator<<(const Face &face) {
        append(face);
        return *this;
    }
    FaceList &operator<<(const QVector<int> &face) {
        append(Face(face));
        return *this;
    }

    FaceList &operator+=(const FaceList &other) {
        const FaceList more = other;
        m_places.reserve(size() + more.size());
        for (const Face &face : more)
            append(face);
        return *this;
    }

    // One corner of a face made another vertex.
    void setCorner(qsizetype face, qsizetype corner, int vertex) { m_corners[m_places.at(face).start + corner] = vertex; }
    // Every corner made the vertex number(its vertex) gives.
    template <typename Number>
    void renumber(const Number &number) {
        int *corners = m_corners.data();
        for (const Place &place : std::as_const(m_places))
            for (int i = place.start; i < place.start + place.count; ++i)
                corners[i] = number(corners[i]);
    }
    // Every face turned over: its corners the other way round.
    void turnOver() {
        int *corners = m_corners.data();
        for (const Place &place : std::as_const(m_places))
            std::reverse(corners + place.start, corners + place.start + place.count);
    }

    // Whether the two are the very same shared data, not merely equal.
    bool isSameAs(const FaceList &other) const {
        return size() == other.size() && m_corners.constData() == other.m_corners.constData()
            && m_places.constData() == other.m_places.constData();
    }
    // Tells of each array it is made of: where it is, and its size in bytes.
    template <typename Visit>
    void eachArray(const Visit &visit) const {
        visit(m_corners.constData(), qint64(m_corners.capacity()) * qint64(sizeof(int)));
        visit(m_places.constData(), qint64(m_places.capacity()) * qint64(sizeof(Place)));
    }
    bool operator==(const FaceList &other) const {
        if (size() != other.size())
            return false;
        if (isSameAs(other))
            return true;
        for (qsizetype face = 0; face < size(); ++face)
            if (at(face) != other.at(face))
                return false;
        return true;
    }
    bool operator!=(const FaceList &other) const { return !(*this == other); }

private:
    struct Place {
        int start, count;
    };
    void write(qsizetype start, const Face &face) {
        m_corners.resize(start + face.size());
        std::copy(face.begin(), face.end(), m_corners.data() + start);
    }
    void replace(qsizetype face, const Face &corners) {
        const QVector<int> own = corners;
        Place &place = m_places[face];
        if (own.size() > place.count) {
            place.start = int(m_corners.size());
            write(place.start, own);
        } else {
            std::copy(own.cbegin(), own.cend(), m_corners.data() + place.start);
        }
        place.count = int(own.size());
    }

    QVector<int> m_corners;
    QVector<Place> m_places;
};
