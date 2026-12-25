---
paths:
  - "sta/src/si/**"
  - "sta/tests/unit/si_*_test.cpp"
---

# Crosstalk

The numerics (STA-121, plan §5.10.2) are plain values in, so test them without a design.
`si::VictimSolver::of(victim)` (`src/si/victim.hpp`) reads a victim net's RC network with its
driver's resistance; `noise(aggressor, ramp, receivers)` gives each receiver's `Pulse` per volt
the aggressor swings. Pulses of several aggressors add up. `Victim::caps` includes every
coupling at its full value, never times `coupling_cap_factor`. `lumped_pulse()` is the closed
form without wire resistance.

`si::holding_resistance()` (`src/si/holding.hpp`) is how strongly a cell holds an output at a
rail, by `NoiseRegion`; a switching driver's is `delaycalc::driver_resistance()`. Both can be
missing: never take that for an ideal driver, which has no noise.

`parasitics::Elimination` solves an RC network's equations for many right-hand sides, loops
included; `parasitics::Topology` shorts its 0-ohm resistors first.

`select_aggressors()` (`aggressors.hpp`) picks a net's neighbours, `Windows` (`windows.hpp`) says when they may
switch with it, `Exclusions` (`exclusions.hpp`) holds the scenario's `StaCrosstalkIgnore` objects, and
`crosstalk_delta()` (`delta.hpp`) lines the noise up.
