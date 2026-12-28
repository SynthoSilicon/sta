---
paths:
  - "sta/src/delaycalc/**"
  - "sta/src/report/delay_calculation.*"
  - "sta/tests/unit/delay_calc_test.cpp"
  - "sta/tests/unit/rc_delay_test.cpp"
  - "sta/tests/unit/current_source_test.cpp"
  - "sta/tests/unit/incremental_test.cpp"
  - "sta/src/*/voltage_model*"
  - "sta/tests/unit/voltage_models_test.cpp"
---

# Delay calculation

Delay calculation (STA-050, plan §5.7): `engine->delay_calc(view, scenario)` is the
scenario's `delaycalc::DelayCalc` (`src/delaycalc/delay_calc.hpp`), kept until the
database changes, then updated. It holds per-edge `EdgeTiming` (`delay`/`slew[min_max][in_rf][out_rf]`,
NaN where the edge has no such transition), vertex slews (canonical: the full 0-to-1
ramp; convert with `Thresholds::to_table`/`to_canonical`), loads, port drives and ideal
nets. The edges are kept packed (`packed_timing.hpp`), as they are most of what timing takes in memory:
`edge()` unpacks one, and `edge_delay()` reads one case of it, for loops over many. `src/delaycalc/nldm.hpp` is the table side (`arc_delay`, `transitions`, `lookup`
with extrapolation), plain values in, so test it without a design. The corner binding
gives each leaf's library (`CornerBinding::libraries`); each library's `Thresholds`
(with its conversion factors: call `derive()` after changing one by hand) is worked out
once per run and looked up per leaf. Slews stay full ramps inside; transitions users
give or reports show are in the `transition_*_pct` measure (10–90 % by default). Tests compute
expected values from the synthetic library's closed forms
(`tests/unit/delay_calc_test.cpp`).

Nets with resistance (STA-051, plan §5.7.3-5.7.4) are reduced once per driver before
slews propagate (`Calculator::reduce_nets`): `driver_load(vertex, mm, rf)` is the pi model
the driver sees and `wire(edge, mm, rf)` a load's moments, null on a net timed without
resistance (lumped, ideal, or with `set_load` on the net). Use `driver_load`, not `load`,
to look an arc up. `ceff.hpp` is the cell side (`arc_delay` with a `PiModel`),
`wire.hpp` the wire side (`WireModel`, `wire_timing`); both are plain values in.
Voltages there are fractions of the transition done, so a falling edge's thresholds go
through `progress`/`slew_start`/`slew_end` first. On a net between two voltages they are fractions of the
driver's swing: measure a load with `load_fractions(thresholds, rf, crossing(edge, mm))`, never without the crossing. `run` fails, and nothing is kept, when a
net's RC doesn't join a driver to every pin (STA-DLY-006). A new input to the delays needs
a case in `rc_delay_test.cpp`'s `FollowsEverythingItDependsOn`.
`report::delay_calculation` works an arc out again with the same functions; keep it on
them so it can't disagree.

Current sources (STA-052, plan §5.7.5; `delay_calc_model` `auto` and `ccs`): `current_source.hpp` keeps each
library waveform as times at `wave_fractions` and follows the output through them; `wave.hpp` is the
waveform a wire gets. `cell_timing` in `edge_timing.hpp` is the one place that chooses between
currents and tables: call it (or `DelayCalc::cell_case`, `net_case`), never `arc_delay` directly, so that
reports, estimates and SPICE decks agree. With currents a driver also depends on its receivers' tables and
on what those receivers drive (`for_each_feeder` in `update`). `current_library.hpp` in the tests
gives the synthetic library currents and receivers.

Statistical timing (STA-112, plan §5.9.3): `sigma(edge, mm, in, out)` is each cell delay's standard deviation, from
`variation.hpp`: LVF tables, else the corner's ratios. It is kept only with `Options::statistical`. With `Options::moments` the libraries'
moments count too: the mean shift is in the delay itself (`what_if.hpp` has to add it as well), and `third()` is the third moment.

`DelayCalc::update` makes the next result from the last one, bit for bit what `run` gives
(plan §5.12.2). It compares every input with what the last result read: a new input is kept in
the result and compared there, queueing the vertices it is for, or makes `update` run in full.
Add it to `incremental_test.cpp`'s random edits and `FollowsEachDependency` too.

`Overrides` (`overrides.hpp`) are what the user gives instead of calculated values or adds
to them, resolved to the graph's edges, checks and vertices. `edge()` has an absolute delay in
place of the calculated one; increments are apart in `added()`, as they aren't derated:
`Derates::delay()` adds them, so take a path's delays from there. `Slacks` applies those of
checks. What may be overridden is checked in `model/overrides.cpp` without a linked netlist.

Voltage models (STA-134, plan §5.11.6): `voltage_scaling.hpp` interpolates looked-up values
between libraries and measures the errors, without a database; `model/voltage_model.hpp` has
the object's checks, its command's text and the hash check, `results/voltage_models.hpp` the
commands. `power::LibraryChooser` reads the models for timing. `interpolated_cell.hpp` makes a cell with
tables of its own between two libraries', margins included, so nothing else in timing knows of it but what goes by a
cell's address or ids: that asks `CornerBinding::interpolated` or `library_cell()`. A new field of a cell, pin or arc
that timing reads has to be interpolated there. SKY130's figures are checked in `sky130_voltage_test.tcl`.
