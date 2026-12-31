#pragma once

#include "scenefiletext.h"
#include "usdsink.h"

// The .usda text of what a UsdSink is handed, as sendUsda has always written it.
class UsdaText : public UsdSink {
public:
    explicit UsdaText(const SceneSink &bytes);
    bool stage(const QVector<UsdMeta> &meta) override;
    bool open(UsdOpening spec, QByteArrayView type, QByteArrayView name, const QVector<UsdMeta> &meta) override;
    bool attribute(bool custom, bool uniform, UsdType type, bool array, QByteArrayView name, const UsdSent &value, int firstTime, qsizetype count,
                   const UsdSampleAt &sampleAt, const QVector<UsdMeta> &meta) override;
    bool relationship(QByteArrayView name, const QVector<QByteArray> &targets, bool list) override;
    bool connection(UsdType type, QByteArrayView name, QByteArrayView target) override;
    bool close() override;
    bool finish() override;

private:
    void indent();
    void addMeta(const UsdMeta &meta);
    void addType(bool custom, bool uniform, UsdType type, bool array, QByteArrayView name);
    void addValue(const UsdSent &value);
    void addMatrix(const QMatrix4x4 &matrix);

    scenefile::TextOut m_out;
    int m_depth = 0;
    QVector<QByteArray> m_open;
};
