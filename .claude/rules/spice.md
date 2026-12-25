---
paths:
  - "sta/src/spice/**"
  - "sta/tools/fetch_pdk.sh"
  - "sta/tests/unit/spice_*_test.cpp"
---

# SPICE correlation

Groundwork (STA-080, plan §5.16.1), four parts that don't know each other but for
`Setup`, and what the inputs of a cell must do (STA-081, §5.16.4); decks, bisection and
commands are later issues:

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

A new simulator is an enum value in `schema_ext.py`, a case in `default_command`,
`results_file` and `parse_results`, and a sample written by hand in the tests: never a
file from a vendor or a customer (§0).

`tools/fetch_pdk.sh` puts SKY130, GF180MCU and IHP SG13G2 into `STA_PDK_DIR`; the tests
that need one skip without it. ngspice reads SKY130's and GF180MCU's models as they
are; IHP's MOS models need its Verilog-A compact models compiled first (its
`libs.tech/verilog-a/openvaf-compile-va.sh`, with OpenVAF).
