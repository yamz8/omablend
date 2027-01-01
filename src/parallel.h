#pragma once

#include <QtGlobal>

#include <algorithm>
#include <atomic>
#include <exception>
#include <thread>
#include <vector>

// The most runs work is split into: one a processor.
inline int mostRuns() {
    static const int processors = int(std::max(1u, std::thread::hardware_concurrency()));
    return processors;
}

// Splits 0 to count into even runs, one for each processor, and does each in a
// thread of its own: work(begin, end, run). Fewer than least a run aren't
// worth a thread, so small meshes are done where they are. The runs are in
// order, so results kept by run can be joined as if done one after another.
// Returns how many runs there were.
//
// What the runs read must be const, or a plain pointer: indexing a QVector that
// isn't detaches it when it is shared, and threads doing that together crash.
//
// What a run throws, as when there is no memory left, is thrown on here once
// all of them are done: out of a thread it would end the program.
template <typename Work>
int inRuns(qsizetype count, qsizetype least, const Work &work) {
    const int runs = int(std::clamp<qsizetype>(count / std::max<qsizetype>(least, 1), 1, mostRuns()));
    const auto from = [&](int run) { return count * run / runs; };
    std::vector<std::exception_ptr> thrown(static_cast<size_t>(runs));
    const auto tried = [&](int run) {
        try {
            work(from(run), from(run + 1), run);
        } catch (...) {
            thrown[size_t(run)] = std::current_exception();
        }
    };
    std::vector<std::thread> threads;
    threads.reserve(size_t(runs));
    for (int run = 1; run < runs; ++run)
        threads.emplace_back([&tried, run] { tried(run); });
    tried(0);
    for (std::thread &thread : threads)
        thread.join();
    for (const std::exception_ptr &one : thrown)
        if (one)
            std::rethrow_exception(one);
    return runs;
}

// The same, over and over: work(begin, end, round) for every round, none of
// them begun before the whole of the one before is done. The threads are made
// once for all the rounds, as to make them takes longer than a short round. What
// it does must not throw. Returns how many threads it took beside this one.
//
// Each run is done by whichever thread comes first, so that one the system has
// put aside, as it does when others want the processors, holds nobody up.
template <typename Work>
int inRounds(qsizetype count, qsizetype least, int rounds, const Work &work) {
    const int runs = int(std::clamp<qsizetype>(count / std::max<qsizetype>(least, 1), 1, mostRuns()));
    const qint64 all = qint64(runs) * rounds;
    // Of all the runs of all the rounds, one after another.
    std::atomic<qint64> next{0}, done{0};
    inRuns(runs, 1, [&](qsizetype, qsizetype, int) {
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
