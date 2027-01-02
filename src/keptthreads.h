#pragma once

#include <exception>
#include <vector>

#include "parallel.h"

// inRuns() for work that comes many times a frame, as each step of a brush
// does: the threads are kept from one time to the next, as starting seven takes
// longer than much of what they are then given to do. This thread takes the
// first run and then whatever no other has begun, so one that the system is
// slow to wake holds nobody up. Any run may thus be done by any thread: what
// work() reads must not be thread_local.
//
// It may be called from several threads, and from within a run.
namespace KeptThreads {
// Does what(with, run) for each run from 0 to runs, and is back once all are done.
void share(int runs, void (*what)(void *with, int run), void *with);
// How many threads there are, started when they are first needed and never
// again. A test counts these.
int started();
} // namespace KeptThreads

template <typename Work>
int inKeptRuns(qsizetype count, qsizetype least, const Work &work) {
    const int runs = int(std::clamp<qsizetype>(count / std::max<qsizetype>(least, 1), 1, mostRuns()));
    if (runs == 1) {
        work(qsizetype(0), count, 0);
        return 1;
    }
    std::vector<std::exception_ptr> thrown(static_cast<size_t>(runs));
    const auto tried = [&](int run) {
        try {
            work(count * run / runs, count * (run + 1) / runs, run);
        } catch (...) {
            thrown[size_t(run)] = std::current_exception();
        }
    };
    using Tried = decltype(tried);
    KeptThreads::share(runs, [](void *with, int run) { (*static_cast<Tried *>(with))(run); }, const_cast<void *>(static_cast<const void *>(&tried)));
    for (const std::exception_ptr &one : thrown)
        if (one)
            std::rethrow_exception(one);
    return runs;
}

// The same, over and over: work(begin, end, round) for every round, none of
// them begun before the whole of the one before is done. What it does must not
// throw. Returns how many threads it took beside this one, at most.
//
// Each run is done by whichever thread comes first, so that one the system has
// put aside, as it does when others want the processors, holds nobody up.
template <typename Work>
int inRounds(qsizetype count, qsizetype least, int rounds, const Work &work) {
    const int runs = int(std::clamp<qsizetype>(count / std::max<qsizetype>(least, 1), 1, mostRuns()));
    const qint64 all = qint64(runs) * rounds;
    // Of all the runs of all the rounds, one after another.
    std::atomic<qint64> next{0}, done{0};
    inKeptRuns(runs, 1, [&](qsizetype, qsizetype, int) {
        int asked = 0;
        for (qint64 at = next.load(); at < all;) {
            const qint64 round = at / runs, run = at % runs;
            if (done.load(std::memory_order_acquire) < round * runs) {
                if (++asked > 200)
                    std::this_thread::yield();
                at = next.load();
                continue;
            }
            // Another that took it meanwhile leaves the one after it in at.
            if (!next.compare_exchange_weak(at, at + 1))
                continue;
            work(count * run / runs, count * (run + 1) / runs, int(round));
            done.fetch_add(1, std::memory_order_release);
            asked = 0;
            at = next.load();
        }
    });
    return runs - 1;
}
