---
paths:
  - "sta/src/search/**"
  - "sta/tests/unit/clock_*"
  - "sta/tests/unit/{arrivals,crpr,data_checks,derates,depth_derates,exceptions,gating,nochange,latches,mode_arcs,paths,pulses,relations,slacks,statistical,incremental,limits,audit}_test.cpp"
  - "sta/tests/unit/{path_listing,search_fixture}.hpp"
---

# Search: disabled arcs, clocks, arrivals, slack

Mode arcs (STA-061, plan §5.8.3): `engine->mode_graph(view, mode)` is what a mode's constants,
`set_disable_timing` and the option `async_pin_to_output_paths` leave of the timing graph (`src/search/mode_arcs.hpp`):
`passes(edge)`, `disabled`, `check_disabled`, `value(vertex)`. Per-mode code walks its
`graph`, not `engine->graph(view)`: a mode that breaks a loop itself has its own copy, with
the same ids.

Clocks (STA-060, plan §5.8.2): `engine->clock_network(view, mode)` is the mode's
`search::ClockNetwork` (`src/search/clock_network.hpp`): resolved `Clock`s (a generated one's
waveform derived from its master; check `valid`), and each clock's `ClockPoint`s (`at(v)`
for the clocks at a vertex). A `Reach` is a mask of (clock edge, transition here) pairs.
`engine->clock_arrivals(view, scenario)` adds delays: `arrival()` is relative to the
clock's edge (add `waveform[edge]`) and includes an ideal clock's network latency at its
clock pins; `raw()` doesn't, for data branching off the network. Follow clocks with
`ClockNetwork::edge_kind()` and `transitions()`, which leave out disabled arcs. `sdc::derive_waveform` is the only place a
generated waveform is worked out. In an SDC command, `context.graph()` is the timing graph.

Arrivals (STA-061): `engine->arrivals(view, scenario)` is the scenario's `search::Arrivals`:
`at(vertex)` gives one `Arrival` per tag (clock, its edge, clock used as data, exception
state, `no_latency`), relative to the clock's edge like clock arrivals. Clock -1 is data no clock
launched, kept only when a max or min delay may time it.
 Tests share `tests/unit/search_fixture.hpp`.

Slack (STA-062): `engine->slacks(view, scenario)` is the scenario's `search::Slacks`:
`required()` beside each arrival, `slack(vertex, mm)`, `endpoints()` and `summary()` per path
group, and `for_each_check(vertex)` for every number of each check. It is an error, never a
wrong number, when something STA doesn't apply yet would change it: whoever adds a check takes it out of
`report_left_out()`. Edge arithmetic is only in `relations.hpp`.

Clock gates (STA-065): `ClockNetwork::gates()` finds plain cells where data gates a clock; `Slacks::GateCheck` has
their margins and opening edge, one per clock. The enable is a path's end, so `Exceptions` knows it too.

Data checks (STA-065): a check against data has `Check::against` and no `clock_vertex`. Its required time follows the
arrivals at another data pin, so `update()` queues the checked pin when those change.

Paths (STA-067): `find_paths(slacks, query)` in `src/search/paths.hpp` lists the worst paths per
endpoint and path group. It walks back over `Arrivals::for_each_fanin()`: a new way for data to
arrive goes there, never only into the arrivals. `ClockArrivals::way()` is a clock's way to a
pin, `source_way()` a generated clock's way from its master; a change to how clock arrivals or
source latencies merge has to change them too. A start's `reference` and `external` are kept beside
its arrival (`Arrivals::Start`), so reports can print them apart. `tests/unit/paths_test.cpp`
compares with a listing of every path.

Exceptions (STA-063, plan §5.8.5): `Arrivals::exceptions()` is the mode's `search::Exceptions`
(`src/search/exceptions.hpp`). A tag's state says which exceptions its paths are matching;
`Arrivals::next(tag, v, rf)` is the tag after `v`, and anything that follows arrivals over an edge
must use it (or `Fanin::from_tag` going back). `effect()` gives what applies at an endpoint.
Two states are equal only as numbers of one `Arrivals`. `tests/unit/exceptions_test.cpp` applies the
same exceptions to a listing of every path (`path_listing.hpp`): add a new rule to both.

Derates (STA-110, plan §5.9.1): `ClockArrivals::derates()` is the scenario's `search::Derates`
(`src/search/derates.hpp`). `DelayCalc::edge()` has none in it: anything that adds up arrivals,
required times or paths takes `ClockArrivals::clock_delay()` (a clock's network) or `data_delay()`
(from the launching clock pin on), never the raw delay, or a way traced back won't match its arrival.
A new input to the factors needs a case in `derates_test.cpp`'s `FollowEachDependency`.

Depth derates (STA-111, plan §5.9.2): with `aocv_enabled` each leaf and net has its own factors in `Derates`, for clocks and for
data, from `path_extents()` (the fewest cells and the widest box of any path through it) and `DepthTables`. No single path may have
a smaller depth or a larger distance than its cells were given: anything new that starts, ends or passes on paths goes into
`path_extents.cpp` too, and `DepthDerates.NoPathIsWorse` compares with a listing of every path. After an edit
`Derates::changed_edges()` puts the edges with another factor into the changes that the clocks, arrivals and slacks follow.
A new input needs a case in `depth_derates_test.cpp`'s `FollowsEachDependency`.

Statistical timing (STA-112, plan §5.9.3): `Derates::sigmas()` is 0 unless it is on; a `Spread` (`spread.hpp`: the
variance, and the third moment counted against the slack) then stands beside every
time (`clock_spread()`, `data_spread()`, `spread()` of an arrival) and is empty otherwise; third moments are kept only when some cell or
check has one. A path's slack isn't a
sum along it: only `Check::slack()` has it, from the path's own mean and spreads, by `margin()`, which has to grow with either of the two. Data arrivals keep the worst
mean, the largest variance and the largest third moment (`worst()`), which may be several paths', so `slack(vertex)` is a bound; `Slacks::exact_varied()` and
`find_paths()` find the real worst path. `ClockArrivals` keeps one real way. Anything new that adds a delay to an
arrival adds its spread there too, in `path_listing.hpp` as well. A new input needs a case in `statistical_test.cpp`'s
`FollowsEachDependency`.

CRPR (STA-066, plan §5.8.8): `search::Crpr` (`src/search/crpr.hpp`) gives what a launching and a
capturing clock's ways share. The credit belongs to a path, not to an arrival:
`Slacks::Credits(slacks, check).of(start)` is the only way to get it, `Check::credit` is set only on a
path's own check, and `required()` and `slack(vertex)` have none. `endpoints()` are exact below
`crpr_threshold` and for each group's worst; `find_paths()` always. `path_listing.hpp` works the credit
out again from whole ways: a change to the rules goes in both. A new input needs a case in
`crpr_test.cpp`'s `FollowsEachDependency`.

Latches (STA-064, plan §5.8.6): data that comes while a latch is open is a `Fanin::Kind::borrow` start at its
output, made in `Arrivals::each_borrow()`. `DataBuilder::borrow()` works it out after the plain arrivals, over
loops too. `latches.hpp` says what opens a latch, `Arrivals::latch_pair()` which edges a check there compares.
`Check::opens`, `borrowed()` and `limited` are for reports. `path_listing.hpp` finds borrowed starts again in
`through_latch()`: a change to the rules goes in both. A new input needs a case in `latches_test.cpp`'s
`FollowsEachDependency`.

Updates (STA-091, plan §5.12.2): `ClockArrivals`, `Arrivals` and `Slacks` have an `update()` that makes the next
result from the last one and what changed before it (`DelayChanges`, `ClockChanges`, `ArrivalChanges`), bit for bit
what `run()` gives. A new input to a step is compared there, or makes it run in full; a new thing a step gives has to
be in its changes. Compare with `util::same_bits`, never `==`, which takes 0 for -0 and NaN for different. A result
others may hold is changed only through `util::reuse()`. `Engine::worked()` says how much each step worked out.
Every such change goes in `incremental_test.cpp`'s random edits and `FollowsEachDependency`.

Pulse widths and periods (STA-065, plan §5.8.7): `check_pulses()` (`pulses.hpp`) reads a finished `Slacks`
too, and saves nothing; it has no part in the slack.

Limits and audit (STA-068, plan §5.8.9): `check_limits()` (`limits.hpp`) and `audit()` (`audit.hpp`) read a
finished `Slacks` or `ClockNetwork` and save nothing. A new `AuditKind` needs its row in `audit_kinds`, `audit_possible()` if it
needs slacks or delays, a fixture in `audit_test.cpp` and its row in `COMMANDS.md`. The kinds about
supplies are in `upf/voltage_checks.hpp`, with their fixtures in `voltage_checks_test.cpp`.

For reports (STA-071): `ModeArcs::cuts()` builds a mode's arcs again and records why each arc is cut, so a new
reason to cut one needs its `ArcCut::Why`; `constants()` (`constants.hpp`) says where constants come from;
`ArrivalOptions::every_exception` keeps false paths as tags, for `Slacks::exception_uses()` only;
`class_slacks()` has each endpoint's worst by class of check; `PathQuery::unconstrained` lists paths that end unchecked.
