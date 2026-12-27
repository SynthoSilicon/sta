#pragma once
// STA's only door to threads (plan §4.3). Work is split into chunks that
// depend only on the item count and grain, never on the thread count, and
// reductions combine per-chunk partials in chunk order: results are
// identical for any number of threads.
//
// Backends, chosen at build time (le_extension.cmake, STA_PARALLEL):
//   tbb      oneTBB in a task_arena of `concurrency` threads (needs le::tbb, LE-1)
//   threads  a pool of concurrency - 1 std::jthreads plus the caller (default
//            until LE-1)
//   serial   everything on the calling thread, for debugging

#include <array>
#include <cstddef>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace sta::util
{
    class Executor
    {
    public:
        /// @brief Runs work on up to `concurrency` threads at once (the caller
        /// included); less than 1 means 1.
        explicit Executor(int concurrency = 1);
        ~Executor();
        Executor(const Executor &) = delete;
        Executor &operator=(const Executor &) = delete;

        /// @brief Changes the thread count (Layout Engine's `max_concurrency`,
        /// re-read at each update). Not while work runs.
        void set_concurrency(int concurrency);
        int concurrency() const;
        /// @brief "tbb", "threads" or "serial".
        static const char *backend();

        /// @brief The number of chunks parallel_for makes of `n` items.
        static std::size_t chunk_count(std::size_t n, std::size_t grain);

        /// @brief Calls fn(begin, end) for consecutive chunks of [0, n), each
        /// `grain` items long (the last may be shorter; a grain of 0 means 1),
        /// possibly in parallel. Returns when all are done; the first
        /// exception a chunk throws is rethrown here. Called from inside a
        /// chunk, it runs serially on that thread.
        void parallel_for(std::size_t n, std::size_t grain, const std::function<void(std::size_t begin, std::size_t end)> &fn);

        /// @brief Runs each function, possibly in parallel.
        template <class... Fns>
        void parallel_invoke(Fns &&...fns)
        {
            std::array<std::function<void()>, sizeof...(Fns)> tasks = {std::function<void()>(std::forward<Fns>(fns))...};
            parallel_for(tasks.size(), 1, [&](std::size_t begin, std::size_t end) { for (std::size_t i = begin; i < end; ++i) tasks[i](); });
        }

        /// @brief Deterministic reduction: map(begin, end) gives each chunk's
        /// partial, and the partials are folded in chunk order starting from
        /// `identity` with combine(accumulated, partial).
        template <class T, class Map, class Combine>
        T reduce(std::size_t n, std::size_t grain, T identity, Map &&map, Combine &&combine)
        {
            std::vector<T> partials(chunk_count(n, grain), identity);
            const std::size_t g = grain == 0 ? 1 : grain;
            parallel_for(partials.size(), 1,
                         [&](std::size_t begin, std::size_t end)
                         {
                             for (std::size_t c = begin; c < end; ++c)
                                 partials[c] = map(c * g, std::min(n, (c + 1) * g));
                         });
            T result = std::move(identity);
            for (T &partial : partials)
                result = combine(std::move(result), std::move(partial));
            return result;
        }

        /// @brief The calling thread's slot, 0 .. concurrency() - 1, for
        /// ThreadLocal. A thread outside this executor's work gets 0.
        int worker_index() const;

        struct Impl;

    private:
        std::unique_ptr<Impl> impl_;
    };

    /// @brief Per-thread scratch for work on one Executor: local() is the
    /// calling thread's own T. Make it before the parallel work and read
    /// all() after; don't change the executor's concurrency in between.
    template <class T>
    class ThreadLocal
    {
    public:
        explicit ThreadLocal(const Executor &executor, const T &initial = T())
            : executor_(executor), slots_(static_cast<std::size_t>(executor.concurrency()), Slot{initial})
        {
        }
        T &local() { return slots_[static_cast<std::size_t>(executor_.worker_index())].value; }
        /// @brief Every slot, in worker order.
        std::vector<T> all() const
        {
            std::vector<T> values;
            for (const Slot &slot : slots_)
                values.push_back(slot.value);
            return values;
        }

    private:
        struct alignas(64) Slot  // one cache line each: no false sharing
        {
            T value;
        };
        const Executor &executor_;
        std::vector<Slot> slots_;
    };

    /// @brief A batch of tasks run together by wait(), possibly in parallel.
    class TaskGroup
    {
    public:
        explicit TaskGroup(Executor &executor) : executor_(executor) {}
        void run(std::function<void()> task) { tasks_.push_back(std::move(task)); }
        /// @brief Runs every task added since the last wait().
        void wait()
        {
            std::vector<std::function<void()>> tasks = std::exchange(tasks_, {});
            executor_.parallel_for(tasks.size(), 1, [&](std::size_t begin, std::size_t end) { for (std::size_t i = begin; i < end; ++i) tasks[i](); });
        }

    private:
        Executor &executor_;
        std::vector<std::function<void()>> tasks_;
    };

    /// @brief From how many bytes on touch() is worth it.
    inline constexpr std::size_t big_memory = std::size_t(1) << 20;
    /// @brief Writes to every page of memory that holds nothing yet, in parallel.
    void touch(void *memory, std::size_t bytes, Executor &executor);
}
