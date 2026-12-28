---
paths:
  - "sta/src/spice/**"
  - "sta/tools/fetch_pdk.sh"
  - "sta/src/results/live_path.*"
  - "sta/src/results/spice_correlation.*"
  - "sta/src/report/spice_correlation.*"
  - "sta/tests/unit/spice_*_test.cpp"
---

# SPICE correlation

Groundwork (STA-080, plan §5.16.1), four parts that don't know each other but for
`Setup`, and what the inputs of a cell must do (STA-081, §5.16.4), the decks (STA-082,
§5.16.2-3), the search for a check's limit (STA-083, §5.16.5), the commands around them (STA-084, §5.16.7), and library cells on their own (STA-086, §5.16.9):

- `setup.hpp`: `setup_at(root, setup, corner)` is what a `StaSpiceSetup` means at a
  corner, with absolute file names (a simulator runs in another directory). Use it
  rather than the objects. A corner's section replaces the section of every model that
  has one. Nothing is cached, and no edit of these classes changes timing
  (`Scope::none` in `incremental::invalidation`).
- `cell_netlists.hpp`: `CellNetlists` has the port order of each `.subckt` in SPICE or
  CDL files; it keeps no devices. `match_ports` says which Liberty pin, pg_pin or supply
  each port is. Internal Liberty pins have no port. Some libraries (IHP SG13G2) have no
  pg_pins: their supply ports come from the setup's `StaSpiceSupply` objects.
- `runner.hpp`: `run_jobs` starts processes with `posix_spawn` (a fork would copy a large
  session's page tables), each in its own process group so that a time limit stops
  what it started too. It is one thread that polls, not `util::Executor`: the work is
  in the processes. It reaps only its own children by process id; never use
  `waitpid(-1)`, since Tcl and Layout Engine have children too. The machines it must run
  on have glibc 2.28 and Linux 4.18: no `posix_spawn_file_actions_addchdir_np`, no
  `pidfd_open`. Simulators go on when `le_shell` itself is stopped while it waits.
- `results.hpp`: `parse_results` reads what a simulator printed for `.meas`; names in
  lower case, and no value for one that failed. ngspice exits with 0 even when a
  measurement failed or the results are missing, so read them whatever the exit code. Its
  MAX and MIN over a window outside the run are 0, not a failure.
  The ngspice sample in the tests is its real output, and a test runs ngspice when it
  is on `PATH`; the other formats come from open-source readers and writers of them and
  haven't been checked against the programs (RES-07).
- `cell_logic.hpp`: `CellLogic` is a cell without timing: outputs and next state from its
  Liberty functions, ff, latch and statetable groups. Unknown stays unknown: never guess
  a value, or a simulation would be compared with an arc that didn't switch. Nothing is
  cached; build it per cell and use it for all its arcs.
- `sensitize.hpp`: `sensitize` finds the shortest list of single pin changes that ends in
  an arc's transition, or in a check's pair of edges. The tests go through the vectors
  again with a small model of each cell written by hand; with `STA_PDK_DIR` they cover
  every arc of the PDKs, and with `STA_SPICE=1` too ngspice runs them on the transistors.
- `chain.hpp`: `chain` joins the `sensitize` ways of a row of cells into changes of one
  source and of the cells' other inputs, and checks them with `CellLogic`.
- `circuit.hpp`: `Circuit` writes a deck's text. Every node and instance name goes through
  `name()`, which makes it one SPICE takes and that no other has in any case.
- `bench.hpp`: what every deck has: a circuit whose cells are on the design's supplies
  (`Netlisted::rails`, from `DeckInputs::supplies`) or else their corner's
  (`Bench`), and the waveforms that drive it. A simulation must end at `run_end()`:
  ngspice gives up when a run ends a whole or half step after a source's last corner.
- `bisect.hpp`: `MarginSearch` finds the smallest margin that passes. A margin is how long
  the edge that should be first comes before the other, for every kind of check, so more
  is always safer.
- `constraint.hpp`: `ConstraintDeck` has one text for all margins, which differ in
  `.param sta_margin`; its result is the time measured between the edges at the pins, not
  the parameter. `measure_constraints` runs the simulator until each margin is known.
- `decks.hpp`: `DeckWriter` makes the decks of a path under one scenario, `arc_deck` one of
  a library cell. The STA values are nominal and worked out along the deck, so nothing in
  them comes from another path. A deck has the net's RC as `parasitics::Topology` gives
  it, which joins nodes across zero resistance: use its node for a pin.
  A `crosstalk` deck has a stage twice and a `glitch` deck a held net (STA-124, §5.16.6): `disturb()`
  makes the neighbours' sources, and the next `wires()` takes their couplings off the ground. What they
  are and when they start comes from `Engine::crosstalk_details` and `si::Glitches::detail`; a new
  kind of noise needs its starts there, not worked out again.
- `deck_set.hpp`: `path_decks` for many paths, `glitch_decks` for stored glitches, `manifest`, `write_decks`. Nothing here is
  cached. The golden decks are rewritten by two disabled tests (`WriteGoldenDecks`, `WriteGoldenCrosstalkDecks`); read the
  difference before committing it.
- `correlation.hpp`: a deck directory's `manifest.tcl` and `results.tcl`, read and written,
  and `simulate_decks`. The files are parsed, never evaluated: they may come from someone
  else. A glitch's height is in volts (`in_volts`), everything else in seconds. Its width takes a second
  simulation, at half of the height the first found (`sta_half_height`). A word added to the manifest needs `parse_manifest` too, which refuses what it
  doesn't know.
- `library_check.hpp`: `library_decks`, decks of a library's cells at points of its own
  tables (STA-086, §5.16.9), with `library_setup` in place of `setup_at` and `Supplies`
  without a corner: the library's own voltages and temperature. Such a deck has a
  `LibraryPoint`, in the manifest, the objects and the report, and no path, scenario or
  slack. Slews in a `LibraryPoint` are the table's own; `arc_deck` and `constraint_deck`
  take canonical ones. With a `Between` (`-voltages`, STA-134) the deck is the lower library's
  at `Setup::voltages`, and its quantities have the value interpolated by the logarithm (a
  check's along a line); `NamedDeck::linear` has the linear ones, for the `StaVoltageModel`
  that `run_spice_library_check` makes from the run.
- `results/live_path.hpp` puts a stored path back on the timing graph, so that its decks are
  those of the path it was stored from; a field that decks need and `StaPath` lacks has to
  be found again there. `results/spice_correlation.hpp` has the commands and makes the
  objects; it holds no lock while the simulator runs. `report/spice_correlation.hpp` is the
  text, from the files alone.

`pretend_simulator.sh` in `tests/data/spice` measures STA's own values times a factor.
`tests/data/spice` has transistor netlists and models of our own for the synthetic
library. They have nothing to do with its delays: a test with them says that a deck runs
and measures everything, not that the delays agree.

A new simulator is an enum value in `schema_ext.py`, a case in `default_command`,
`results_file` and `parse_results`, and a sample written by hand in the tests: never a
file from a vendor or a customer (§0).

`tools/fetch_pdk.sh` puts SKY130, GF180MCU and IHP SG13G2 into `STA_PDK_DIR`; the tests
that need one skip without it. Compare delays only with `sky130-extracted`, which it makes
with Magic from the layouts: the netlists in SKY130 and GF180MCU have no parasitics, so the
cells are too fast. After a change to what it makes, count up the number at the end of
`sky130_extracted_source`, or a directory that is there already stays as it is.
`tests/tcl/sky130_correlation_test.tcl` (with `STA_SPICE=1`) holds STA to limits against
ngspice at a typical, a slow and a fast corner, nightly in the CI job `spice`; the limits and why are in the plan's RES-09.
`tests/tcl/sky130_library_test.tcl` does so for three cells of the library on their own. ngspice reads SKY130's and GF180MCU's models as they
are; IHP's MOS models need its Verilog-A compact models compiled first (its
`libs.tech/verilog-a/openvaf-compile-va.sh`, with OpenVAF).
