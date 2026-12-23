#pragma once

#include <QMutex>
#include <QVector>

// The last few answers worked out for large meshes, which picking, the edit
// overlay and the counts all ask for again and again while nothing changes.
// A key is matched by whether it is the very same shared data, never by
// comparing contents; keeping the key here is what makes that safe, since
// data that is shared is copied before it is changed.
template <typename Key, typename Answer>
class Recent {
public:
    // weight is how many faces the key has: beyond most of them in all, the
    // answers longest unused are let go.
    template <typename Work>
    Answer get(const Key &key, qsizetype weight, const Work &work) {
        // Quicker made than remembered.
        if (weight < 1000)
            return work();
        {
            QMutexLocker lock(&m_mutex);
            for (qsizetype i = 0; i < m_kept.size(); ++i) {
                if (m_kept[i].key.isSameAs(key)) {
                    m_kept.move(i, 0);
                    return m_kept[0].answer;
                }
            }
        }
        const Answer answer = work();
        QMutexLocker lock(&m_mutex);
        m_kept.prepend({key, answer, weight});
        qsizetype total = 0;
        for (qsizetype i = 0; i < m_kept.size(); ++i) {
            total += m_kept[i].weight;
            if (i > 0 && (i >= 4 || total > most)) {
                m_kept.resize(i);
                break;
            }
        }
        return answer;
    }

private:
    static constexpr qsizetype most = 2500000;
    struct Kept {
        Key key;
        Answer answer;
        qsizetype weight;
    };
    QMutex m_mutex;
    QVector<Kept> m_kept;
};
