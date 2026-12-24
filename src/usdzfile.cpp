#include "usdzfile.h"

#include <array>

namespace {
constexpr int aligned = 64;
// A zip's sizes and places are 32 bits, and a .usdz may not use the longer
// form.
constexpr qint64 most = 0xffffffffll;

void number(QByteArray *out, quint32 value, int bytes) {
    for (int i = 0; i < bytes; ++i)
        out->append(char(value >> (8 * i) & 0xff));
}

// A zip's checksum, CRC-32, carried on over another piece. Eight tables take
// eight bytes at a time.
quint32 summed(quint32 sum, QByteArrayView piece) {
    static const auto tables = [] {
        std::array<std::array<quint32, 256>, 8> made{};
        for (quint32 i = 0; i < 256; ++i) {
            quint32 c = i;
            for (int bit = 0; bit < 8; ++bit)
                c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
            made[0][i] = c;
        }
        for (size_t t = 1; t < 8; ++t)
            for (size_t i = 0; i < 256; ++i)
                made[t][i] = made[0][made[t - 1][i] & 0xff] ^ (made[t - 1][i] >> 8);
        return made;
    }();
    const auto *at = reinterpret_cast<const uchar *>(piece.data());
    const uchar *end = at + piece.size();
    for (; end - at >= 8; at += 8) {
        sum ^= quint32(at[0]) | quint32(at[1]) << 8 | quint32(at[2]) << 16 | quint32(at[3]) << 24;
        sum = tables[7][sum & 0xff] ^ tables[6][sum >> 8 & 0xff] ^ tables[5][sum >> 16 & 0xff] ^ tables[4][sum >> 24]
            ^ tables[3][at[4]] ^ tables[2][at[5]] ^ tables[1][at[6]] ^ tables[0][at[7]];
    }
    for (; at < end; ++at)
        sum = tables[0][(sum ^ *at) & 0xff] ^ (sum >> 8);
    return sum;
}
} // namespace

// What stands before a file's data, or in the list at the end.
QByteArray UsdzFile::header(const Entry &entry, bool listed) {
    QByteArray out(listed ? "PK\1\2" : "PK\3\4", 4);
    if (listed)
        number(&out, 10, 2); // Made by version 1.0,
    number(&out, 10, 2);     // which is enough to read it.
    number(&out, 0, 2);      // No flags,
    number(&out, 0, 2);      // and nothing compressed.
    // The day a zip's calendar begins, so the same scene is the same file.
    number(&out, 0, 2);
    number(&out, 0x21, 2);
    number(&out, ~entry.sum, 4);
    number(&out, quint32(entry.size), 4);
    number(&out, quint32(entry.size), 4);
    number(&out, quint32(entry.name.size()), 2);
    if (listed) {
        number(&out, 0, 2); // Nothing extra, no comment, the first disk,
        number(&out, 0, 2);
        number(&out, 0, 2);
        number(&out, 0, 2); // and nothing to say of the file.
        number(&out, 0, 4);
        number(&out, quint32(entry.at), 4);
        return out + entry.name;
    }
    // The data's place is made even by a field that is there for nothing
    // else; the field has a head of four bytes itself.
    int extra = int(aligned - (entry.at + out.size() + 2 + entry.name.size()) % aligned) % aligned;
    if (extra > 0 && extra < 4)
        extra += aligned;
    number(&out, quint32(extra), 2);
    out += entry.name;
    if (extra) {
        number(&out, 0x1986, 2); // As USD's own writer marks it.
        number(&out, quint32(extra - 4), 2);
        out += QByteArray(extra - 4, '\0');
    }
    return out;
}

bool UsdzFile::put(QByteArrayView bytes) {
    if (m_device->pos() + bytes.size() > most) {
        m_error = QStringLiteral("a .usdz can't be larger than 4 GB");
        return false;
    }
    return m_device->write(bytes.data(), bytes.size()) == bytes.size();
}

bool UsdzFile::begin(const QByteArray &name) {
    m_entries << Entry{name, m_device->pos()};
    return put(header(m_entries.last(), false));
}

bool UsdzFile::write(QByteArrayView piece) {
    Entry &entry = m_entries.last();
    entry.sum = summed(entry.sum, piece);
    entry.size += piece.size();
    return put(piece);
}

bool UsdzFile::end() {
    const qint64 after = m_device->pos();
    return m_device->seek(m_entries.last().at) && put(header(m_entries.last(), false)) && m_device->seek(after);
}

bool UsdzFile::finish() {
    const qint64 from = m_device->pos();
    for (const Entry &entry : std::as_const(m_entries))
        if (!put(header(entry, true)))
            return false;
    QByteArray out("PK\5\6", 4);
    number(&out, 0, 4); // One disk, this one.
    number(&out, quint32(m_entries.size()), 2);
    number(&out, quint32(m_entries.size()), 2);
    number(&out, quint32(m_device->pos() - from), 4);
    number(&out, quint32(from), 4);
    number(&out, 0, 2); // No comment.
    return put(out);
}
