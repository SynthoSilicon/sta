---
paths:
  - "sta/src/si/**"
  - "sta/tests/unit/{si_*,glitches}_test.cpp"
---

# Crosstalk

The numerics (STA-121, plan §5.10.2) are plain values in, so test them without a design.
`si::VictimSolver::of(victim)` (`src/si/victim.hpp`) reads a victim net's RC network with its
driver's resistance; `noise(aggressor, ramp, receivers)` gives each receiver's `Pulse` per volt
the aggressor swings. Pulses of several aggressors add up. `Victim::caps` includes every
coupling at its full value, never times `coupling_cap_factor`. `lumped_pulse()` is the closed
form without wire resistance.

`si::holding_resistance()` (`src/si/holding.hpp`) is how strongly a cell holds an output at a
rail, by `NoiseRegion`. From transition tables it depends on the glitch's height (`HoldingResistance::at()`), so
`GlitchCalculator::solve()` repeats until the two agree. A switching driver's is `delaycalc::driver_resistance()`. Both can be
missing: never take that for an ideal driver, which has no noise.

`parasitics::Elimination` solves an RC network's equations for many right-hand sides, loops
included; `parasitics::Topology` shorts its 0-ohm resistors first.

`select_aggressors()` (`aggressors.hpp`) picks a net's neighbours, `Windows` (`windows.hpp`) says when they may
switch with it, `Exclusions` (`exclusions.hpp`) holds the scenario's `StaCrosstalkIgnore` objects, and
`crosstalk_delta()` (`delta.hpp`) lines the noise up and follows the net while its driver, a `SaturatingDriver`, replaces the charge.
The pulses' `R_d` only counts there for what the wire keeps at the receiver. `CrosstalkCalculator` (`crosstalk.hpp`) puts these together for
one net; its `detail()` gives a report what is behind a delta, from the same code, so the two can't disagree.

The engine works crosstalk out in passes: pass 0 is timing without it, and each next one has the
deltas of the one before (`Engine::crosstalk_pass`). Every pass keeps its own `Timing`, and an update goes
through them all in order, so a result never depends on what was timed before. `delay_calc()`, `arrivals()`
and `slacks()` without a pass give the last.

A saved delta depends on the net's and its neighbours' RC, the slews, loads, bindings and thresholds of their drivers, the
receivers' thresholds, the arrivals and clocks that make their windows, the clock groups, the exclusions and the `crosstalk_*`
options. `disturbed()` in `engine.cpp` turns what changed into the nets to work out again: a new input is
added there, or makes it run in full, and goes into `incremental_test.cpp`'s random edits.

Glitches (STA-123, plan §5.10.4): `worst_glitch()` (`glitch.hpp`) adds neighbours' pulses on a held net up as their
windows allow, `GlitchCalculator` (`glitches.hpp`) works one net out and finds each receiver's limit, and
`Engine::glitches()` does all nets anew each time: nothing is saved. A net nothing says how strongly
it is held is listed (`unheld()`), not passed. Unknown neighbours (an estimate's couplings) are for crosstalk delays
only: glitches leave them out, and without a known one `sta_glitches` only warns (`STA-SI-003`). What both calculators read of a net is in `NetReader` (`net_reader.hpp`).

Not to be mistaken: `DelayCalc::edge()` has the deltas in it, `DelayCalc::crosstalk(edge)` is that part alone, without
derates; `Derates::crosstalk()` has its derate. CRPR leaves it out unless launch and capture are the same edge.
