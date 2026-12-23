#pragma once

#include <QtGlobal>

#include <algorithm>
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
template <typename Work>
int inRuns(qsizetype count, qsizetype least, const Work &work) {
    const int runs = int(std::clamp<qsizetype>(count / std::max<qsizetype>(least, 1), 1, mostRuns()));
    const auto from = [&](int run) { return count * run / runs; };
    std::vector<std::thread> threads;
    for (int run = 1; run < runs; ++run)
        threads.emplace_back([&, run] { work(from(run), from(run + 1), run); });
    work(from(0), from(1), 0);
    for (std::thread &thread : threads)
        thread.join();
    return runs;
}
