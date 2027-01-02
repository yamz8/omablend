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
