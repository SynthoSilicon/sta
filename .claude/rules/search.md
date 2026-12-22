---
paths:
  - "sta/src/search/**"
  - "sta/tests/unit/clock_*"
---

# Search: clocks

Clocks (STA-060, plan §5.8.2): `engine->clock_network(view, mode)` is the mode's
`search::ClockNetwork` (`src/search/clock_network.hpp`): resolved `Clock`s (a generated one's
waveform derived from its master; check `valid`), and each clock's `ClockPoint`s (`at(v)`
for the clocks at a vertex). A `Reach` is a mask of (clock edge, transition here) pairs.
`engine->clock_arrivals(view, scenario)` adds delays: `arrival()` is relative to the
clock's edge (add `waveform[edge]`) and includes an ideal clock's network latency at its
clock pins; `raw()` doesn't, for data branching off the network. Follow clocks with
`clock_edge()` and `clock_transitions()`. `sdc::derive_waveform` is the only place a
generated waveform is worked out. In an SDC command, `context.graph()` is the timing graph.
