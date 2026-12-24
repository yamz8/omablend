#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QFileDevice>
#include <QString>
#include <QVector>

// A .usdz as it is written: a zip archive with nothing compressed and every
// file's data starting at a multiple of 64 bytes, so a reader can use it where
// it lies. The first file is the scene, and the rest what it names.
//
// A file's size and checksum stand before its data, and are only known after
// it, so each is written a piece at a time and its beginning then filled in:
// the device has to be one that can go back.
class UsdzFile {
public:
    explicit UsdzFile(QFileDevice *device) : m_device(device) {}
    // Starts a file with this name, in plain letters with forward slashes.
    bool begin(const QByteArray &name);
    bool write(QByteArrayView piece);
    // Ends the one begun.
    bool end();
    // Writes the list of files that an archive ends with. Nothing may follow.
    bool finish();
    // Why one of them said false.
    QString error() const { return m_error.isEmpty() ? m_device->errorString() : m_error; }

private:
    struct Entry {
        QByteArray name;
        qint64 at = 0; // Where its header is.
        qint64 size = 0;
        quint32 sum = ~0u;
    };
    static QByteArray header(const Entry &entry, bool listed);
    bool put(QByteArrayView bytes);

    QFileDevice *m_device;
    QVector<Entry> m_entries;
    QString m_error;
};
