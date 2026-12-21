// The parallel layer (STA-004, plan §4.3).

#include "engine/engine.hpp"
#include "util/parallel.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <thread>
#include <vector>

using sta::util::Executor;

TEST(Parallel, EveryIndexExactlyOnce)
{
    for (int threads : {1, 2, 8})
    {
        Executor executor(threads);
        for (std::size_t n : {0u, 1u, 7u, 1000u})
            for (std::size_t grain : {0u, 1u, 3u, 64u})
            {
                std::vector<std::atomic<int>> hits(n);
                executor.parallel_for(n, grain,
                                      [&](std::size_t begin, std::size_t end)
                                      {
                                          for (std::size_t i = begin; i < end; ++i)
                                              ++hits[i];
                                      });
                for (std::size_t i = 0; i < n; ++i)
                    ASSERT_EQ(hits[i].load(), 1) << threads << " threads, n " << n << ", grain " << grain << ", i " << i;
            }
    }
}

TEST(Parallel, ChunksDependOnlyOnCountAndGrain)
{
    EXPECT_EQ(Executor::chunk_count(10, 3), 4u);
    EXPECT_EQ(Executor::chunk_count(9, 3), 3u);
    EXPECT_EQ(Executor::chunk_count(0, 3), 0u);
    EXPECT_EQ(Executor::chunk_count(5, 0), 5u);
    for (int threads : {1, 3})
    {
        Executor executor(threads);
        std::vector<std::pair<std::size_t, std::size_t>> seen(4);
        executor.parallel_for(10, 3, [&](std::size_t begin, std::size_t end) { seen[begin / 3] = {begin, end}; });
        EXPECT_EQ(seen, (std::vector<std::pair<std::size_t, std::size_t>>{{0, 3}, {3, 6}, {6, 9}, {9, 10}}));
    }
}

TEST(Parallel, ObservedConcurrencyStaysWithinTheLimit)
{
    for (int limit : {1, 3})
    {
        Executor executor(limit);
        std::atomic<int> active{0}, peak{0};
        executor.parallel_for(48, 1,
                              [&](std::size_t, std::size_t)
                              {
                                  const int now = ++active;
                                  int seen = peak.load();
                                  while (now > seen && !peak.compare_exchange_weak(seen, now))
                                      ;
                                  std::this_thread::sleep_for(std::chrono::milliseconds(1));
                                  --active;
                              });
        EXPECT_LE(peak.load(), limit) << Executor::backend();
        EXPECT_GE(peak.load(), 1);
    }
}

TEST(Parallel, FloatSumIsIdenticalForAnyThreadCount)
{
    // Values spanning many magnitudes, so the order of additions matters.
    std::vector<double> values(100000);
    for (std::size_t i = 0; i < values.size(); ++i)
        values[i] = std::sin(static_cast<double>(i)) * std::pow(10.0, static_cast<double>(i % 17) - 8);
    std::vector<double> sums;
    for (int threads : {1, 2, 8})
    {
        Executor executor(threads);
        sums.push_back(executor.reduce(
            values.size(), 1000, 0.0,
            [&](std::size_t begin, std::size_t end)
            {
                double s = 0;
                for (std::size_t i = begin; i < end; ++i)
                    s += values[i];
                return s;
            },
            [](double a, double b) { return a + b; }));
    }
    EXPECT_EQ(std::memcmp(&sums[0], &sums[1], sizeof(double)), 0);
    EXPECT_EQ(std::memcmp(&sums[0], &sums[2], sizeof(double)), 0);
}

TEST(Parallel, ReduceCombinesInChunkOrder)
{
    Executor executor(4);
    const std::vector<int> order = executor.reduce(
        10, 2, std::vector<int>{}, [](std::size_t begin, std::size_t) { return std::vector<int>{static_cast<int>(begin)}; },
        [](std::vector<int> a, std::vector<int> b)
        {
            a.insert(a.end(), b.begin(), b.end());
            return a;
        });
    EXPECT_EQ(order, (std::vector<int>{0, 2, 4, 6, 8}));
}

TEST(Parallel, InvokeAndTaskGroupRunEverything)
{
    Executor executor(3);
    std::atomic<int> a{0}, b{0}, c{0};
    executor.parallel_invoke([&] { a = 1; }, [&] { b = 2; }, [&] { c = 3; });
    EXPECT_EQ(a + b + c, 6);

    sta::util::TaskGroup group(executor);
    std::atomic<int> count{0};
    for (int i = 0; i < 20; ++i)
        group.run([&] { ++count; });
    EXPECT_EQ(count.load(), 0);  // tasks run in wait()
    group.wait();
    EXPECT_EQ(count.load(), 20);
}

TEST(Parallel, NestedWorkRunsWithoutDeadlock)
{
    Executor executor(4);
    std::atomic<long> total{0};
    executor.parallel_for(8, 1,
                          [&](std::size_t, std::size_t)
                          {
                              executor.parallel_for(100, 10, [&](std::size_t begin, std::size_t end) { total += static_cast<long>(end - begin); });
                          });
    EXPECT_EQ(total.load(), 800);
}

TEST(Parallel, ExceptionsReachTheCaller)
{
    Executor executor(4);
    EXPECT_THROW(executor.parallel_for(100, 1,
                                       [](std::size_t begin, std::size_t)
                                       {
                                           if (begin == 37)
                                               throw std::runtime_error("chunk 37");
                                       }),
                 std::runtime_error);
    // The executor still works afterwards.
    std::atomic<int> count{0};
    executor.parallel_for(10, 1, [&](std::size_t, std::size_t) { ++count; });
    EXPECT_EQ(count.load(), 10);
}

TEST(Parallel, ThreadLocalSlotsAreDisjoint)
{
    for (int threads : {1, 4})
    {
        Executor executor(threads);
        sta::util::ThreadLocal<long> counts(executor, 0);
        executor.parallel_for(10000, 7,
                              [&](std::size_t begin, std::size_t end) { counts.local() += static_cast<long>(end - begin); });
        long total = 0;
        for (long count : counts.all())
            total += count;
        EXPECT_EQ(total, 10000);
        EXPECT_EQ(counts.all().size(), static_cast<std::size_t>(executor.concurrency()));
    }
}

TEST(Parallel, ConcurrencyCanChange)
{
    Executor executor(2);
    executor.set_concurrency(5);
    EXPECT_EQ(executor.concurrency(), Executor::backend() == std::string("serial") ? 1 : 5);
    executor.set_concurrency(0);
    EXPECT_EQ(executor.concurrency(), 1);
    std::atomic<int> count{0};
    executor.parallel_for(10, 1, [&](std::size_t, std::size_t) { ++count; });
    EXPECT_EQ(count.load(), 10);
}

TEST(Parallel, EngineFollowsMaxConcurrency)
{
    le::ext::register_all(); // the engine reaches the liberty extension
    le::Session session;
    le::ext::ExtensionContext ctx(session.handle(), "sta");
    const auto engine = sta::engine(ctx);
    {
        le::WriteView view = session.write();
        view.set_max_concurrency(3);
    }
    engine->sync_concurrency(session.read());
    const int expected = Executor::backend() == std::string("serial") ? 1 : 3;
    EXPECT_EQ(engine->executor().concurrency(), expected);
}
