#pragma once

#include <QByteArray>
#include <QMatrix4x4>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QVector2D>
#include <QVector3D>
#include <QVector4D>

#include <functional>

// What a walk over a scene hands a USD writer. Values stay typed, so the same
// walk can write today's .usda text or, later, a crate, without either one
// knowing how the other spells a number.

enum class UsdOpening { Def, Class, Over };

// The type name a property is declared with. Array-ness is separate, so
// "float3[]" is Float3 and an array, not a different type.
enum class UsdType {
    Bool, Int, Float, String, Token, Asset,
    Float2, Float3, Float4, Double3,
    Half3, Color3f, Color4f, Point3f, Normal3f, Vector3f, TexCoord2f,
    Quatf, Matrix4d,
};

// A value as the scene has it, not as characters. Empty is a declaration with
// no value, as an output is. Visibility is inherited or invisible, kept as a
// bool so the words are the text writer's and not the walk's.
struct UsdSent {
    enum class Kind {
        Empty, Bool, Int, Float, String, Token, Asset, Visibility,
        Vec2, Vec3, Vec4, Ints, Floats, Bools, Tokens, Strings,
        Vec2s, Vec3s, Vec4s, Matrix, Matrices,
    };
    Kind kind = Kind::Empty;
    bool boolean = false;
    int integer = 0;
    float number = 0;
    QString text;
    QVector2D vec2;
    QVector3D vec3;
    QVector4D vec4;
    QVector<int> ints;
    QVector<float> floats;
    QVector<char> flags; // Bools, 0 or 1.
    QVector<QVector2D> vec2s;
    QVector<QVector3D> vec3s;
    QVector<QVector4D> vec4s;
    QStringList texts;
    QMatrix4x4 matrix;
    QVector<QMatrix4x4> matrices;

    bool operator==(const UsdSent &other) const;
    bool operator!=(const UsdSent &other) const { return !(*this == other); }
};

enum class UsdMetaKind { String, Token, Int, Tokens, Reference };

// One piece of metadata, on the stage, a prim or an attribute, in the order
// given. prepend is the list op on apiSchemas and references.
struct UsdMeta {
    QByteArray key;
    UsdMetaKind kind = UsdMetaKind::String;
    bool prepend = false;
    QString text;
    int integer = 0;
    QStringList tokens;
    QByteArray path;
};

// Asked for each frame from firstTime, and maybe again for a neighbour, so a
// writer can drop a stretch where nothing changes. Valid only during the call.
using UsdSampleAt = std::function<UsdSent(qsizetype)>;

// The calls the walk makes. A view is only valid for the call; a writer that
// keeps it copies it. finish() is the last call, and is false when a byte
// sink along the way refused a piece.
class UsdSink {
public:
    virtual ~UsdSink() = default;
    virtual bool stage(const QVector<UsdMeta> &meta) = 0;
    virtual bool open(UsdOpening spec, QByteArrayView type, QByteArrayView name, const QVector<UsdMeta> &meta) = 0;
    virtual bool attribute(bool custom, bool uniform, UsdType type, bool array, QByteArrayView name, const UsdSent &value, int firstTime,
                           qsizetype count, const UsdSampleAt &sampleAt, const QVector<UsdMeta> &meta) = 0;
    // list is a bracketed list of targets even when there is one, which a
    // single relationship is not.
    virtual bool relationship(QByteArrayView name, const QVector<QByteArray> &targets, bool list) = 0;
    virtual bool connection(UsdType type, QByteArrayView name, QByteArrayView target) = 0;
    virtual bool close() = 0;
    virtual bool finish() = 0;
};
