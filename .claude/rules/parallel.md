---
paths:
  - "sta/src/util/**"
  - "sta/tests/unit/parallel_test.cpp"
---

# Parallel work

Parallel work (STA-004) goes through the engine's `util::Executor`
(`engine->executor()`): `parallel_for(n, grain, fn(begin, end))`,
`parallel_invoke`, `reduce` (deterministic), `TaskGroup` and `ThreadLocal`.
Chunks depend only on `n` and `grain`, so keep any floating-point
accumulation per chunk and combine with `reduce`. The backend is chosen by
the `STA_PARALLEL` CMake cache variable (`auto`, `tbb`, `threads`, `serial`);
`auto` is `tbb` when Layout Engine provides `le::tbb` (LE-1, which the pinned
Layout Engine does), else `threads`. After
changing parallel code, run the parallel tests under each backend:
`cmake -DSTA_PARALLEL=<backend> .le/build`, then build `sta_tests` and run
`ctest -R sta.Parallel --repeat until-fail:10`, and set it back to `auto`.

Never ask the engine for one of its steps (`parasitics()`, `graph()`, ...)
from inside `parallel_for`: some hold their lock while they run parallel work
themselves, so a full set of threads waiting for that lock would never end.
