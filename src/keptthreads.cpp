#include "keptthreads.h"

#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>

namespace {
struct Job {
    int runs;
    void (*what)(void *with, int run);
    void *with;
    std::atomic<int> next{0}, done{0};
};

// Never taken down: its threads may be waiting here when the program ends.
struct Pool {
    std::mutex lock;
    std::condition_variable wanted, finished;
    std::deque<std::shared_ptr<Job>> jobs; // Those with runs nobody has begun.
    int threads = 0;
};
Pool &pool() {
    static Pool *const one = new Pool;
    return *one;
}

// Does the runs of a job that nobody has begun. What the job points to is there
// for as long as one of its runs isn't done, and is touched at no other time.
void help(Job *job) {
    for (int run = job->next.fetch_add(1); run < job->runs; run = job->next.fetch_add(1)) {
        job->what(job->with, run);
        if (job->done.fetch_add(1, std::memory_order_acq_rel) + 1 == job->runs) {
            // Held for a moment, so that who is about to wait doesn't miss it.
            { const std::lock_guard<std::mutex> held(pool().lock); }
            pool().finished.notify_all();
        }
    }
}

void serve() {
    Pool &all = pool();
    std::unique_lock<std::mutex> held(all.lock);
    for (;;) {
        all.wanted.wait(held, [&] { return !all.jobs.empty(); });
        const std::shared_ptr<Job> job = all.jobs.front();
        if (job->next.load() >= job->runs) {
            all.jobs.pop_front();
            continue;
        }
        held.unlock();
        help(job.get());
        held.lock();
    }
}
} // namespace

void KeptThreads::share(int runs, void (*what)(void *with, int run), void *with) {
    Pool &all = pool();
    const auto job = std::make_shared<Job>();
    job->runs = runs, job->what = what, job->with = with;
    {
        const std::lock_guard<std::mutex> held(all.lock);
        for (; all.threads < mostRuns() - 1; ++all.threads)
            std::thread(serve).detach();
        all.jobs.push_back(job);
    }
    if (runs > 2)
        all.wanted.notify_all();
    else
        all.wanted.notify_one();
    help(job.get());
    std::unique_lock<std::mutex> held(all.lock);
    // No longer to be found by those who wake too late.
    all.jobs.erase(std::remove(all.jobs.begin(), all.jobs.end(), job), all.jobs.end());
    all.finished.wait(held, [&] { return job->done.load(std::memory_order_acquire) == runs; });
}

int KeptThreads::started() {
    const std::lock_guard<std::mutex> held(pool().lock);
    return pool().threads;
}
