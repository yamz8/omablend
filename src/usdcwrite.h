#pragma once

#include "usdsink.h"

#include <memory>

class QIODevice;

// A crate file (.usdc) of version 0.8.0, the binary form readers have taken
// since 2019. Arrays are written as they are handed over, so a mesh of a
// million faces is not held a second time. Integer and token tables are
// packed, because that version's readers unpack them and will not take them
// plain; arrays stay plain, which those readers accept.
class UsdcFile : public UsdSink {
public:
    explicit UsdcFile(QIODevice *file);
    ~UsdcFile() override;

    bool stage(const QVector<UsdMeta> &meta) override;
    bool open(UsdOpening spec, QByteArrayView type, QByteArrayView name, const QVector<UsdMeta> &meta) override;
    bool attribute(bool custom, bool uniform, UsdType type, bool array, QByteArrayView name, const UsdSent &value, int firstTime,
                   qsizetype count, const UsdSampleAt &sampleAt, const QVector<UsdMeta> &meta) override;
    bool relationship(QByteArrayView name, const QVector<QByteArray> &targets, bool list) override;
    bool connection(UsdType type, QByteArrayView name, QByteArrayView target) override;
    bool close() override;
    bool finish() override;

private:
    struct Data;
    std::unique_ptr<Data> d;
};
