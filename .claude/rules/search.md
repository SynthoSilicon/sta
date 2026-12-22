---
paths:
  - "sta/src/search/**"
  - "sta/tests/unit/clock_*"
  - "sta/tests/unit/{arrivals,mode_arcs}_test.cpp"
  - "sta/tests/unit/search_fixture.hpp"
---

# Search: disabled arcs, clocks, arrivals

Mode arcs (STA-061, plan §5.8.3): `engine->mode_graph(view, mode)` is what a mode's constants
and `set_disable_timing` leave of the timing graph (`src/search/mode_arcs.hpp`):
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
`at(vertex)` gives one `Arrival` per tag (clock, its edge, clock used as data), relative to
the clock's edge like clock arrivals. Tests share `tests/unit/search_fixture.hpp`.
