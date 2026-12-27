#include "util/parallel.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <thread>

#if defined(STA_PARALLEL_TBB)
#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/partitioner.h>
#include <oneapi/tbb/task_arena.h>
#endif

namespace sta::util
{
    namespace
    {
        // Which executor's work the current thread is doing, and its slot.
        // Per thread, not per session: it only says what the thread is doing
        // right now, so it holds no extension state (AGENTS.md "State").
        struct Current
        {
            const Executor::Impl *owner = nullptr;
            int index = 0;
        };
        thread_local Current current;

        struct Scope  // sets `current` for the length of a chunk loop
        {
            Current saved;
            Scope(const Executor::Impl *owner, int index) : saved(current) { current = {owner, index}; }
            ~Scope() { current = saved; }
        };

        void run_serial(std::size_t n, std::size_t grain, const std::function<void(std::size_t, std::size_t)> &fn)
        {
            for (std::size_t begin = 0; begin < n; begin += grain)
                fn(begin, std::min(n, begin + grain));
        }
    }

    std::size_t Executor::chunk_count(std::size_t n, std::size_t grain)
    {
        if (grain == 0)
            grain = 1;
        return (n + grain - 1) / grain;
    }

#if defined(STA_PARALLEL_TBB)
    struct Executor::Impl
    {
        int concurrency = 1;
        std::unique_ptr<tbb::task_arena> arena;

        void resize(int n)
        {
            concurrency = n;
            arena = std::make_unique<tbb::task_arena>(n);
        }

        void parallel_for(std::size_t n, std::size_t grain, const std::function<void(std::size_t, std::size_t)> &fn)
        {
            if (current.owner == this || concurrency == 1)
            {
                run_serial(n, grain, fn);
                return;
            }
            const std::size_t chunks = chunk_count(n, grain);
            arena->execute(
                [&]
                {
                    // Isolated: a thread that waits here takes on no other caller's
                    // work, which may want a lock that this caller holds.
                    tbb::this_task_arena::isolate(
                        [&]
                        {
                            tbb::parallel_for(tbb::blocked_range<std::size_t>(0, chunks, 1),
                                              [&](const tbb::blocked_range<std::size_t> &range)
                                              {
                                                  const int index = std::max(0, tbb::this_task_arena::current_thread_index());
                                                  Scope scope(this, index);
                                                  for (std::size_t c = range.begin(); c < range.end(); ++c)
                                                      fn(c * grain, std::min(n, (c + 1) * grain));
                                              },
                                              tbb::simple_partitioner());
                        });
                });
        }
    };

    const char *Executor::backend() { return "tbb"; }

#elif defined(STA_PARALLEL_SERIAL)
    struct Executor::Impl
    {
        int concurrency = 1;
        void resize(int) { concurrency = 1; }
        void parallel_for(std::size_t n, std::size_t grain, const std::function<void(std::size_t, std::size_t)> &fn)
        {
            Scope scope(this, 0);
            run_serial(n, grain, fn);
        }
    };

    const char *Executor::backend() { return "serial"; }

#else
    // concurrency - 1 worker threads plus the caller. One job at a time: a
    // second caller waits for the first to finish.
    struct Executor::Impl
    {
        int concurrency = 1;

        std::mutex job_mutex;  // one job at a time
        std::mutex mutex;      // guards the fields below
        std::condition_variable wake, done;
        std::vector<std::jthread> workers;
        std::uint64_t generation = 0;
        bool stopping = false;
        int busy = 0;  // workers still in the current job

        // The current job.
        const std::function<void(std::size_t, std::size_t)> *fn = nullptr;
        std::size_t n = 0, grain = 1, chunks = 0;
        std::atomic<std::size_t> next{0};
        std::exception_ptr error;
        std::mutex error_mutex;

        ~Impl() { stop(); }

        void stop()
        {
            {
                std::lock_guard lock(mutex);
                stopping = true;
            }
            wake.notify_all();
            workers.clear();  // joins
            stopping = false;
        }

        void resize(int count)
        {
            std::lock_guard job(job_mutex);
            stop();
            concurrency = count;
            for (int i = 1; i < count; ++i)
                workers.emplace_back([this, i] { work(i); });
        }

        void run_chunks(int index)
        {
            Scope scope(this, index);
            for (std::size_t c = next.fetch_add(1); c < chunks; c = next.fetch_add(1))
            {
                try
                {
                    (*fn)(c * grain, std::min(n, (c + 1) * grain));
                }
                catch (...)
                {
                    std::lock_guard lock(error_mutex);
                    if (!error)
                        error = std::current_exception();
                    next = chunks;  // stop handing out chunks
                }
            }
        }

        void work(int index)
        {
            std::uint64_t seen = 0;
            while (true)
            {
                {
                    std::unique_lock lock(mutex);
                    wake.wait(lock, [&] { return stopping || generation != seen; });
                    if (stopping)
                        return;
                    seen = generation;
                }
                run_chunks(index);
                {
                    std::lock_guard lock(mutex);
                    --busy;
                }
                done.notify_one();
            }
        }

        void parallel_for(std::size_t count, std::size_t g, const std::function<void(std::size_t, std::size_t)> &f)
        {
            if (current.owner == this || workers.empty() || chunk_count(count, g) <= 1)
            {
                Scope scope(this, current.owner == this ? current.index : 0);
                run_serial(count, g, f);
                return;
            }
            std::lock_guard job(job_mutex);
            {
                std::lock_guard lock(mutex);
                fn = &f;
                n = count;
                grain = g;
                chunks = chunk_count(count, g);
                next = 0;
                error = nullptr;
                busy = static_cast<int>(workers.size());
                ++generation;
            }
            wake.notify_all();
            run_chunks(0);
            {
                std::unique_lock lock(mutex);
                done.wait(lock, [&] { return busy == 0; });
                fn = nullptr;
            }
            if (error)
                std::rethrow_exception(error);
        }
    };

    const char *Executor::backend() { return "threads"; }
#endif

    Executor::Executor(int concurrency) : impl_(std::make_unique<Impl>()) { set_concurrency(concurrency); }

    Executor::~Executor() = default;

    void Executor::set_concurrency(int concurrency)
    {
        concurrency = std::max(1, concurrency);
        if (impl_->concurrency == concurrency && concurrency != 1)
            return;
        impl_->resize(concurrency);
    }

    int Executor::concurrency() const { return impl_->concurrency; }

    void Executor::parallel_for(std::size_t n, std::size_t grain, const std::function<void(std::size_t, std::size_t)> &fn)
    {
        if (n == 0)
            return;
        impl_->parallel_for(n, grain == 0 ? 1 : grain, fn);
    }

    int Executor::worker_index() const
    {
        if (current.owner != impl_.get())
            return 0;
        return std::min(current.index, impl_->concurrency - 1);
    }

    void touch(void *memory, std::size_t bytes, Executor &executor)
    {
        constexpr std::size_t page = 4096;
        auto *const first = static_cast<volatile std::byte *>(memory);
        executor.parallel_for(bytes, 512 * page, [&](std::size_t begin, std::size_t end) { for (std::size_t i = begin; i < end; i += page) first[i] = std::byte{}; });
    }
}
