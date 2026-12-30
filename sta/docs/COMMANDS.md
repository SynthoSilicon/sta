# sta command reference

Every `sta_*` Tcl command, grouped as in plan §5.15; [`USER_GUIDE.md`](USER_GUIDE.md) shows
how they go together. Each pull request that adds or changes a command updates its entry here
(`tests/tcl/docs_test.tcl` compares this file with `help`). Objects are read and edited with Layout Engine's generated commands
(`get_sta_<type>s`, `create_sta_<type>`, `update_sta_<type>`, `delete_sta_<type>`,
`get_properties`, `report_properties`); those are documented in `OBJECTS.md`.

Times, capacitances and other physical values are in the user units (plan §4.2);
lengths are in microns.

## Setup

### sta_reset

```
sta_reset [-help]
```

Discards the session's timing engine (compiled inputs, timing results and caches)
and starts an empty one. Database objects are not changed, so the next query
compiles everything from them again. Returns nothing.

Libraries are read with the liberty extension's `liberty_read` and `liberty_report`
([its `COMMANDS.md`](https://github.com/SynthoSilicon/liberty/blob/main/docs/COMMANDS.md)),
which STA depends on.

## Scenarios

Corners, modes and scenarios are `StaCorner`, `StaMode` and `StaScenario` objects
(`OBJECTS.md`), made and changed with the generated commands:

```
create_sta_corner -name slow -library_names {lib_ss} -temperature 125
create_sta_supply_voltage -corner sta_corner:slow -name VDDL -voltage 0.72
sta_sdc_eval -mode func {}
create_sta_scenario -name func_slow -mode sta_mode:func -corner sta_corner:slow -hold false
update_sta_scenario sta_scenario:func_slow -active false
current_sta_scenario sta_scenario:func_slow
```

A corner lists its libraries by name: `liberty_read` returns the libraries it read,
and `update_sta_corner sta_corner:slow -library_names {...}` lists them (or
`-early_library_names`/`-late_library_names`).

A corner reads parasitics from the RC corner it names (`get_rc_corners` lists them),
usually one for both early and late analysis:

```
create_sta_corner -name slow -library_names {lib_ss} -rc_corner cworst
```

When they differ, give `-rc_corner_early` and `-rc_corner_late` instead (with only the
early one, late analysis uses it too); giving either with `-rc_corner` is an error
(`STA-SCN-011`). With none of them, the only RC corner is used; when there are several,
name one, or timing fails (`STA-SCN-010`). To use several without defining a scenario,
make the default corner yourself: `create_sta_corner -name default -rc_corner cworst`.

`create_sta_mode -name m`, `sta_read_sdc -mode m` or `sta_sdc_eval -mode m` makes a
mode. A corner defaults to process 1 and 25 C at the libraries' own voltage; a scenario
to setup, hold and design-rule checks, active. With
no scenario defined, the `default` mode, corner (every loaded library) and
scenario are made on first use, so a single-corner flow needs none of these. A
scenario must name a mode and corner that exist (`STA-SCN-001`); a mode or corner a
scenario uses can't be deleted (`STA-SCN-003`). `current_sta_mode` sets the
mode that constraint gets without `-of` (`get_sta_clocks`) and short tokens
(`sta_clock:CLK`) use; with none set, those gets list nothing, so name the mode
(`get_sta_clocks -of sta_mode:func`). `current_sta_scenario` sets the scenario computed
properties read. `get_sta_modes` and `get_sta_scenarios` list every one.

### sta_use_scenarios

```
sta_use_scenarios [-help] scenarios
```

Makes exactly the listed scenarios (names or `sta_scenario:` tokens) active and the
others inactive, as one undo step; `STA-SCN-005` for an unknown one. With no scenario
defined it makes the default one first.

### sta_show_scenarios

```
sta_show_scenarios [-help]
```

Prints each scenario (mode, corner, active, analyses), then each corner's libraries,
process, voltage, temperature, and the RC corners it reads parasitics from for early
and late analysis. An RC corner is followed by `(the only one)` when it is used because
there is no other, and by `(doesn't exist)` when the corner names one there isn't;
`none` means there are no RC corners. `ambiguous (cbest cworst)` lists the RC corners to
choose from: the corner names none and there are several, so its scenarios can't be
timed until it does (`STA-SCN-010`).

## SPICE setups

A `StaSpiceSetup` says how to simulate what STA times, with your own simulator, device
models and cell netlists (`OBJECTS.md` has every field). It is saved with the design.

```
create_sta_spice_setup -name nominal -simulator NGSPICE -cell_netlists {cells.spice}
create_sta_spice_model -setup sta_spice_setup:nominal -file models.lib -section tt
create_sta_spice_corner -setup sta_spice_setup:nominal -corner sta_corner:slow -section ss -temperature 125
create_sta_spice_supply -setup sta_spice_setup:nominal -supply VDD -node vdd
create_sta_spice_pin_map -setup sta_spice_setup:nominal -cell INV_X1 -pin A -spice_pin in
```

A cell's `.subckt` ports are matched to its Liberty pins and pg_pins by name, whatever
the case. `create_sta_spice_pin_map` is for a pin the netlist names otherwise, and
`create_sta_spice_supply` for the supply ports of a library whose cells have no
pg_pins.

Transistor models are written for a simulator. For Xyce give the PDK's own Xyce models,
where it has them; where they name the devices otherwise, the cells' netlist needs those
names too.

ngspice and Xyce are started from `PATH`. For HSPICE and Spectre, or a wrapper that
sends the work elsewhere, give the command:

```
update_sta_spice_setup sta_spice_setup:nominal -command {run_sim -input %deck -log %log}
```

It must wait until the simulation has ended, end with exit code 0 when it went well, and
leave the results where the simulator writes them, beside the deck.

## SPICE correlation

How far STA is from SPICE on paths and glitches of your design:

```
sta_run -count 20
sta_write_spice_decks -setup sta_spice_setup:nominal -paths [get_sta_paths -filter {.slack < 0}] -dir decks
sta_run_spice_correlation -dir decks
sta_show_spice_correlation -dir decks
get_sta_correlation_results -filter {.relative_error > 0.05}
```

### sta_write_spice_decks

```
sta_write_spice_decks [-help] -setup setup -dir directory [-paths list] [-glitches list]
    [-type list] [-side_loads cells|capacitances] [-with_clocks]
```

Writes decks for stored paths and glitches (`sta_run`) into a directory, which it makes if need be.
Timing has to be as it was when they were stored (`STA-SPC-018`), so that the decks
are of what STA calculates now.

| Option | |
|---|---|
| `-paths` | The paths (`get_sta_paths`). This or `-glitches` has to be there |
| `-glitches` | The glitches (`get_sta_glitches`), each in a deck of its own, `g1.sp`, `g2.sp`... |
| `-type` | The decks for each path: any of `stage` (each cell with the net it drives, `p1_s1.sp`, `p1_s2.sp`...), `path` (the whole path, `p1_path.sp`), `clock` (the capturing clock's way, `p1_clock.sp`), `constraint` (the setup, hold, recovery or removal time at the end, `p1_constraint.sp`) and `crosstalk` (what its net's neighbours do to each cell, `p1_x2.sp` for that of `p1_s2.sp`), or `all`. Default: `stage path constraint` |
| `-side_loads` | What stands for the other loads on the nets: their `cells` (the default), or the pins' `capacitances`, which simulate faster |
| `-with_clocks` | Simulates the clocks' cells too, instead of starting at the registers' clock pins |

`p1` is the first path of `-paths`. Beside the decks are `manifest.tcl`, with what each one
measures and STA's values, and `run_all.sh`, which simulates each deck once, for a look at
the waveforms. STA's values in it are without derates and crosstalk, which the simulation
doesn't have either, but for the decks below. A deck that can't be made doesn't stop the others: `manifest.tcl` says
why (`STA-SPC-020`). `manifest.tcl` and `results.tcl` of an earlier call are deleted; its decks
stay unless one has the same name.

With power intent a deck has a source for each of the design's supplies (`v_VDD_AON`...), at its voltage in
the scenario for the path's early or late analysis; one that the mode's power state has off is at 0 V. A cell's power
pin without a known supply or voltage has what the corner or else its library says. Each pin is measured at its own
supply's levels, also on a net between two voltages; there the transition time isn't measured where the
driver's voltage is too low, or its ground too high, to get past both of its thresholds. For a cell that is interpolated between two libraries STA's
values have the voltage model's margins in them, which the simulation doesn't have.

#### Crosstalk and glitches

A `crosstalk` deck is of a cell and its net where a neighbour may switch while the net does, in a
scenario with crosstalk (without it `-type crosstalk` is an error, and `all` has none). The cell is in it twice, once with its neighbours still and once with
them switching. It measures the delay without them (`d_1`), what they add to it (`x_1`, negative on a hold path), and
the transition time with them (`s_1`).

A glitch's deck brings the net to its level through the cell that drives it, by the input that the library
says is weakest, and then has the neighbours switch. It measures the glitch's height at the
receiver (`v_1`, in volts) and how long it is above half of that (`w_1`).

In both, the neighbours are the ones STA counts, at the times it found to be worst, each a ramp
with the fastest transition its driver has. So the comparison is of how STA adds noise up, not of
which neighbours can switch when. The net of an input port has no such deck, nor has a net that is held by
a cell that never switches it, such as a tie cell.

### sta_run_spice_correlation

```
sta_run_spice_correlation [-help] -dir directory [-jobs n]
```

Simulates the decks, at most `-jobs` at once (default: the setting `max_concurrency`), and
searches for the setup and hold times, which takes several simulations each. A glitch takes a second one,
`g1_half.sp`, for its width at half of the height found. It writes
`results.tcl` beside the decks, and stores the values as a `StaCorrelationRun`, which it
returns, in place of an earlier one of the directory. A simulation that fails doesn't stop
the others: its results have the reason (`.message`), and `STA-SPC-021` says how many failed.

The simulator is started as the setup says now; the decks have the models and netlists it
named when they were written.

### sta_run_spice_library_check

```
sta_run_spice_library_check [-help] -setup setup -libraries list -dir directory [-voltages list]
    [-cells patterns] [-points corners|diagonal|all] [-type list] [-corner corner] [-jobs n]
```

Compares libraries themselves with SPICE: whether the tables are what the transistors in the
setup's `cell_netlists` do. It needs no design, only the libraries (`liberty_read`) and a setup.

```
sta_run_spice_library_check -setup nominal -libraries sky130_fd_sc_hd__tt_025C_1v80 -cells {*__inv_1 *__dfxtp_1} -dir check
sta_show_spice_correlation -dir check
get_sta_correlation_results -filter {.cell_name == sky130_fd_sc_hd__inv_1 && .relative_error > 0.05}
```

It simulates each arc and check of the cells at points of its own tables, at the library's own
voltages and temperature (`nom_temperature`), whatever a corner scales them to. Each is a deck of
one cell: a ramp with the table's transition time at the input and the table's load at the output.
The values are stored and reported as those of `sta_run_spice_correlation`, which also simulates
the directory's decks again, and the directory's earlier decks and run are treated the same way.

| Option | |
|---|---|
| `-libraries` | The Liberty libraries, by token or name |
| `-voltages` | Voltages, in volts, between those of the libraries, to simulate the cells at instead; see below. Default: each library at its own voltage |
| `-cells` | The cells, by name or glob pattern. Default: every cell, which for a whole library is tens of thousands of simulations |
| `-points` | The points of each table: `corners` (the default) for the first and last of each index, `diagonal` for those and from the first of both to the last of both, or `all` |
| `-type` | Any of `arc` (delays and transition times, `<cell>_1_arc.sp`...) and `constraint` (setup, hold, recovery, removal and non-sequential times, `<cell>_2_constraint.sp`..., which take several simulations each). Default: both |
| `-corner` | The corner whose `StaSpiceCorner` says the section of the device models. Default: that of the corners with the library, and the models' own if none has one; an error if they differ (`STA-SPC-018`) |
| `-jobs` | As for `sta_run_spice_correlation` |

An arc that switches an output off has no delay to measure and is left out, as is an input's
transition that can't switch the output, though the library has it, where the other can. Where an arc can't be
simulated, `manifest.tcl` says why once, not at each point. In a check the cell's outputs have the smallest load
of its delay tables. The delay of a slow input into a small load can be near 0 or negative: a large
percentage there may be a small time.

With `-voltages` it compares what two libraries interpolate to with SPICE at voltages between theirs,
and stores a `StaVoltageModel` (see "Voltage models" below):

```
sta_run_spice_library_check -setup slow -libraries {sky130_fd_sc_hd__ss_n40C_1v40 sky130_fd_sc_hd__ss_n40C_1v60} \
    -voltages 1.5 -cells {*__inv_1 *__nand2_1 *__dfxtp_1} -points diagonal -dir between
```

- The libraries have to differ only in voltage; the points are those of the lower one's tables. A
  voltage that a library has, or outside theirs, is an error (`STA-UPF-024`).
- STA's value in the results and in `sta_show_spice_correlation` is by the logarithm, and for a check
  along a line. The model has whichever of the two is nearer to SPICE for delays.
- The errors, and so the margins, include how far the libraries themselves are from SPICE: check
  them at their own voltages first, without `-voltages`.
- The run is stored even when no model comes of it; `STA-UPF-027` says why. `sta_run_spice_correlation`
  on the directory simulates again but makes no model.

## Voltage models

A design may have supplies at voltages that no library has. The commands here measure how far off
timing would be if it were interpolated between two libraries, and keep the answer as a
`StaVoltageModel`: which way to interpolate, and by how much to move the values so that they are safe.
STA has no margins of its own to fall back on, as they differ from process to process.

`sta_run` interpolates only with a model, and only when asked to: see "Between two libraries' voltages" under `sta_voltages`.

### sta_analyze_voltage_scaling

```
sta_analyze_voltage_scaling [-help] -libraries list [-cells patterns]
```

Leaves out each library but the lowest and the highest, interpolates it from the two next to it at the
points of its own tables, and compares. Prints the errors at each voltage by both methods, stores the
model in place of an earlier one of the same libraries, and returns it. It needs no design and no
simulator, only three libraries or more that differ in nothing but voltage: with other cells
(among those of `-cells`), temperature, process or thresholds it is an error (`STA-UPF-024`).

```
sta_analyze_voltage_scaling -libraries {ss_n40C_1v35 ss_n40C_1v40 ss_n40C_1v44} -cells {*__inv_* *__nand2_*}
```

Two libraries that are next to each other are only half as far apart as those it compares, so its
margins are larger than timing needs. With two libraries, or for margins that aren't, use
`sta_run_spice_library_check -voltages`.

How the values are worked out:

- Interpolation is of values looked up in the two libraries, linear or linear in the logarithm (linear
  too where a value isn't above 0). The model has the method whose 95 % delay error is smaller.
  Constraint times and capacitances are always linear.
- Errors of delays and transition times are fractions of the real value, or of 10 ps if it is
  shorter; those of capacitances are fractions too. Those of setup, hold and other constraint times
  are times, as such a time may be near 0.
- `early_margin` and `late_margin` are fractions of the interpolated value. At every voltage, 95 % of
  the delays, and of the transition times, are safe once it is moved by that much.
- Constraint times have errors in the model but no margin.
- A cell's supplies that have the same voltage in all of the libraries stay out of it. Others have to
  change together. Libraries without supplies (`pg_pin`) go by `nom_voltage`.
- A table that a library next to its own doesn't have is left out, with a warning (`STA-UPF-025`).

### sta_show_voltage_models

```
sta_show_voltage_models [-help] [-libraries list]
```

Prints the voltage models, or those that have all of the libraries named: the voltages each is for, its
method, margins and errors, the command that made it, and whether it can be used. It can't be when one
of its libraries isn't loaded, or has other contents than when the model was made (`STA-UPF-022`).

### sta_write_voltage_models

```
sta_write_voltage_models [-help] file [-libraries list]
```

Writes them to a Tcl file, as `sta_set_voltage_model` commands, and returns its name. A model is about
libraries, not a design: keep the file beside them, and `source` it in any session that uses them.

### sta_set_voltage_model

```
sta_set_voltage_model [-help] -libraries list -library_hashes list -rails list -range {min max}
    -max_gap volts -method log|linear -statistics list -early_margin fraction -late_margin fraction
    -cells n -points n -source leave_one_out|spice -made_by command [-library_files list]
    [-run_directory directory]
```

Makes a voltage model from values, in place of an earlier one of the same libraries and supplies, and
returns it. Those files consist of it; there is rarely a reason to type it. Its voltages are in volts and its
times in seconds, whatever the user units. `-statistics` has four values for each of `delay`, `slew`,
`constraint` and `capacitance`, of which the last two can be left out: the median error, the one that
95 % stay below, the largest, and the share of values that is too high. Values that don't fit together
are an error (`STA-UPF-023`), as is a library that is loaded with another SHA-256 (`STA-UPF-022`).

To allow for more than was measured, raise the margins:
`update_sta_voltage_model <model> -early_margin 0.06`. They can't be lowered, and nothing else of a model
can be changed. `delete_sta_voltage_model` deletes one.

### sta_read_spice_correlation

```
sta_read_spice_correlation [-help] -dir directory
```

Makes the `StaCorrelationRun` again from `manifest.tcl` and `results.tcl`, such as in another
session, and returns it. Nothing is simulated. Its results refer to the newest stored paths with the same scenario, check, ends,
edges and slack, and glitches with the same scenario, receiver, type and height, or to none. The files are only read, not executed: anything in them that
STA doesn't write is an error (`STA-SPC-017`).

### sta_show_spice_correlation

```
sta_show_spice_correlation [-help] -dir directory [-tolerance fraction] [-time_tolerance time]
    [-count n] [-digits n] [-csv file] [-file file [-append]]
```

Prints how STA's values compare with those in a directory's `results.tcl`: for delays,
transition times, arrivals, constraint times, crosstalk and glitches each, how many were measured, failed and are
outside the limits, then the mean, the spread (standard deviation) and the largest of the errors, as times
and as a percentage of SPICE's value. Then the `-count` (default 10) values furthest beyond
their limits, and the decks that failed.

For decks of `sta_run_spice_library_check` it also lists the `-count` cells that are furthest off, and
for each of the largest differences where in the tables it is: the cell, the transition time (for a
check the data's, then the clock's), the load and the arc's `when`.

An error is STA's value less SPICE's. A value is outside when it is off by more than
`-tolerance` of SPICE's value (default 0.05) and by more than `-time_tolerance` (in user
units; default 5 ps): a large part of a very short delay matters little. For a setup, hold,
recovery or removal time only the second counts, since it may be near 0; `Slack` is the
path's slack with SPICE's value in place of the library's. For a glitch's height it is 10 mV in
place of `-time_tolerance`.

The defaults are what a good comparison reaches. The open PDKs' own libraries are further from SPICE: a fifth to
two thirds of their delays are outside. To find what is wrong with a library or a setup, start with
`-tolerance 0.2 -time_tolerance 0.02` (20 ps), which leaves some 1 to 6 % of theirs. If the median error is over 10 %, see first
whether the cells' netlists have their wires' capacitance.

`-csv` also writes every value to a file, in seconds, volts and farads.

## Timing

### sta_run

```
sta_run [-help] [-full] [-scenarios list] [-no_paths]
    [-from list | -rise_from list | -fall_from list]
    [-through list | -rise_through list | -fall_through list]...
    [-to list | -rise_to list | -fall_to list]
    [-check list] [-in_group list]
    [-count n] [-per_endpoint n] [-distinct_routes] [-path_recalc off|listed|worst]
    [-slack_below time] [-keep] [-delay_calculation] [-max_violations n]
```

Brings timing up to date in the active scenarios, or only those named (which must be
active: `STA-SCN-009`): links the design, then works out delays, clock arrivals, data
arrivals, required times and slack. Only what a change since the last update affects is done again; `-full` links and
times everything again. With no scenario defined it makes the default one first
(an undo step). It prints up to three lines per scenario: what it timed
(`STA-SRC-018`), then for setup and hold the worst slack, the sum of the negative ones and
how many endpoints are violated (`STA-SRC-025`), then the same for the clocks' pulse widths,
periods and skews (`STA-SRC-033`), where there is a limit on any. An endpoint counts once, with its worst
slack. "How slack is worked out" below says what is compared with what.

In a scenario with glitch analysis (the option `glitches`, or the scenario's `noise`) it also works out
the glitches, as `sta_glitches` does. Another line says how many receivers fail and how many nets have
coupling capacitances (`STA-SRC-032`), or a warning that none has (`STA-SI-003`).

**What it stores.** The result is a snapshot, which the command returns: a `StaSnapshot` object
such as `sta_snapshot:update_3`, with a `StaSummary` for each scenario, check and path group,
the worst paths as `StaPath` and `StaPathStep` objects, and the worst checks of the clocks' pulse
widths, periods and skews as `StaClockCheck` objects. `get_sta_snapshots`,
`get_sta_summaries`, `get_sta_paths` and `get_sta_clock_checks` find them, `get_properties` reads them
(`OBJECTS.md`, Results), and `sta_paths -stored $snapshot` prints them. The glitches that are higher than their
receivers bear are `StaGlitch` objects (`get_sta_glitches`), whatever paths were asked for.

Everything that fails is also a `StaViolation` (`get_sta_violations`), whichever paths were asked for: what
`sta_failures` reports of one scenario. Each endpoint, pin or receiver has one for each kind of check
it fails in a scenario. One of a stored path, clock check or glitch refers to it.

| Option | |
|---|---|
| `-from`, `-through`, `-to`, `-in_group`, `-distinct_routes`, `-slack_below` | Which paths and clock checks to store, as in `sta_paths`: with `-from` or `-through` no clock check. The summaries cover every path group whatever these say. |
| `-path_recalc` | Time the stored paths again on their own ("Paths timed on their own"); by default what the option `path_recalc` says. Summaries and violations stay as they are without it. |
| `-check` | A list of `setup`, `hold`, `both` (those two), `pulse_width`, `period` and `skew`. By default what the option `keep_checks` says, and the last three. The clocks' checks have summaries only where they are asked for; setup and hold always have. |
| `-count` | The most paths or clock checks for each scenario, kind of check (setup, recovery, clock gating setup and so on, as `sta_paths` lists them) and path group. By default the option `keep_paths_per_group`, or `-per_endpoint` where that is more. |
| `-per_endpoint` | The most of those to one endpoint; by default the option `keep_paths_per_endpoint`. |
| `-no_paths` | Store no paths or clock checks and, without `-max_violations`, no violations: only the summaries and glitches. The quickest after an edit. Not with the options above or `-delay_calculation`. |
| `-delay_calculation` | Store how each delay on the paths was worked out, as `sta_explain_delay` shows it: a `StaDelayCalculation` on every `StaPathStep` that has a delay. |
| `-max_violations` | The most violations to store for each scenario and kind (default: the option `max_violations`, or none with `-no_paths`; 0: none). |
| `-keep` | Later updates don't delete this snapshot. |

An update deletes the older snapshots, except as many as the option `result_retention` says to
keep (by default 1: only the new one is left) and those marked to keep, with `-keep` or
`update_sta_snapshot $s -keep true`. `delete_sta_snapshot` deletes one. With
`result_retention` 0 and no `-keep` it stores nothing and returns an empty string.

Snapshots aren't saved with the design and `undo` doesn't touch them. No other command makes or
changes one. When the design, its constraints or an option changes, a snapshot stays as it was, and
its `.stale` and that of its paths and clock checks are true.

```tcl
sta_run -count 100 -per_endpoint 3
foreach path [get_sta_paths -filter {.slack < 0}] {
    puts "[get_properties $path .end] [get_properties $path .slack]"
}
set before [sta_run -keep]

sta_set_option glitches true
sta_run
foreach glitch [get_sta_glitches -filter {.type == LOW_UP}] {
    puts "[get_properties $glitch .receiver] [get_properties $glitch .slack] [get_properties $glitch .neighbours.net_name]"
}
```

What fails, by kind:

```tcl
sta_run
foreach v [get_sta_violations -filter {.kind == MAX_CAPACITANCE}] {
    puts "[get_properties $v .name]: [get_properties $v .actual] [get_properties $v .unit], at most [get_properties $v .limit]"
}
```

Why a path is slow, cell by cell:

```tcl
sta_run -count 1 -check setup -delay_calculation
foreach step [get_properties [lindex [get_sta_paths] 0] .steps] {
    set how [get_properties $step .delay_calculation]
    if {$how ne "" && [get_properties $step .through_cell]} {
        puts "[get_properties $step .name] [get_properties $how .input_slew] [get_properties $how .delay_capacitance] [get_properties $how .delay]"
    }
}
```

It gives no slack, but an error, when the number would be wrong because STA doesn't
apply something yet:
- a mode with a `set_timing_derate` option STA can't apply (`STA-SRC-019`; "Timing derates" below), or with a
  `set_max_delay` or `set_min_delay` STA can't honour: one with `-probe`, or whose `-from` or
  `-to` names a pin where paths don't start or end.

What the slack leaves out is listed in a warning (`STA-SRC-022`).
Minimum pulse widths and periods and largest skews have no part in the slack: `sta_paths` and
`sta_clock_pulses` check them.

## Netlist

### sta_bind

```
sta_bind [-help] [-top design] [-allow_black_boxes]
```

Flattens the design to be timed and returns its `design:` token. The design is
`-top`, else the current Layout's design, else the current Schematic's. It needs
a Schematic, so read its Verilog netlist first (`read_verilog -netlist`): a
DEF-only design has no logical connectivity.

Each instance is linked by its design's name:
1. a Liberty cell of that name (the first library read wins) makes it a leaf, even
   if the design also has a stub Schematic (as `cells.v` modules do);
2. else a design with a Schematic holding instances is descended into;
3. else it is a black box (warning `STA-LNK-003`): its pins get no timing arcs.

An instance with no design at all (a placeholder) is error `STA-LNK-002`, unless
`-allow_black_boxes` makes it a black box too.

A leaf gets one pin per Liberty signal pin, connected or not, so unconnected
outputs keep their arcs. Database pins named like the cell's `pg_pin`s are kept
for `sta_supplies`, not timed. Nets are merged across the hierarchy through each
hierarchical pin and the child port of the same name; a merged net is named
after its highest-level segment (`m1`, not `u_mid1/q`), and its other names
still find it. Names are full hierarchical paths (`u_mid1/u_leaf/u_ff/D`).
Placements in the top design's Layout are matched by their hierarchical name,
else by their Instance at the top level.

After linking it reports, once: unconnected inputs (`STA-LNK-004`), nets with
several drivers that aren't all three-state (`STA-LNK-005`), nets with loads and
no driver (`STA-LNK-006`), database pins the cell doesn't have (`STA-LNK-007`),
hierarchical pins with no port in their design (`STA-LNK-008`), then a summary
(`STA-LNK-010`).

| Option | |
|---|---|
| `-top design` | The design to time (`design:NAME`). Saved as `StaAnalysis.top`; without it, `top` is cleared and the current design is linked. |
| `-allow_black_boxes` | Link placeholder instances as black boxes. Saved as the option `link_allow_black_boxes`. |

Both are saved with the design, and only when they differ from what is stored:
linking with neither makes no `StaAnalysis`. Timing commands link by themselves,
and link again when the netlist, Placements, libraries or these settings change;
`sta_bind` links now and reports.

### sta_supplies

```
sta_supplies [-help] [-cells patterns]
```

Prints which supplies the design has and what they feed, from the power intent (`read_upf`) and from
the power pins the netlist connects: each power domain with its cells and primary supply, and each
supply with how many power pins it feeds, the power switches that feed it, and its other names. With
`-cells`, each power pin of those cells with its supply and what said so. It needs no scenario.

- **One supply** is all the supply nets, supply ports and supply set functions connected to each
  other, named after the net or port nearest the top. A power switch's output is another supply than
  its input.
- **A cell's domain** is that of the nearest instance above it, or itself, that a domain names.
- **A power pin's supply** is the first of these that there is:
  1. `connect_supply_net -pins`;
  2. a connection by power pin type (`-pg_type`, `connect_supply_set`), the one naming the nearest
     instance first;
  3. the net it is on in the netlist, by the design port that a supply is connected to, or by its name;
  4. for special cells, their strategy: see below;
  5. its domain's primary supply.
- **Isolation cells** have the isolation supply on their backup power pin, or on their only one.
  **Level shifters** have the strategy's input and output supplies at their two sides, else those of
  the cells before and after them. **Retention registers** have the retention supply on their backup
  pin. **Power switch cells** have the switch's input and output.
- **Which strategy** a cell implements is what `-instance` says; else it is found from where the cell's
  signal comes from and goes to, seen through other level shifters and isolation cells. A buffer
  between a cell and the domain's boundary hides it.
- **Another cell's backup pin** has the one other supply its domain has, if there is just one. When
  there is none and the primary supply isn't switched, it has that; else its supply isn't known
  (`STA-UPF-007`).
- **A signal pin** switches between its cell's `related_power_pin` and `related_ground_pin`. **A port**
  has the `-driver_supply` (inputs) or `-receiver_supply` (outputs) of `set_port_attributes`, else its
  `-related_power_port` and `-related_ground_port`, else the top design's domain's primary supply.

The properties `sta_power_supply`, `sta_ground_supply`, `sta_power_domain` and `sta_supplies` give the
same for one object: see [`OBJECTS.md`](OBJECTS.md). What is on in a mode, and at which voltage:
[`sta_voltages`](#sta_voltages).

### Power states

A mode is timed in the power state that its `power_state` names:

```tcl
create_sta_mode -name sleep -power_state modes.sleep   ;# a row of the power state table `modes`
update_sta_mode sta_mode:func -power_state PD_CORE.RUN ;# a state of a domain or supply set
```

`TABLE.STATE` is a row of a power state table (`add_pst_state`), `OBJECT.STATE` a state from
`add_power_state`. The state's name alone does where only one is called that. A name that none or
several have is an error (`STA-UPF-010`), and so is a state that says two things of one supply
(`STA-UPF-011`): the mode's scenarios aren't timed then. Without a `power_state` everything is on.

A supply that the state doesn't mention is taken as on. A power switch's output that it doesn't
mention is off when all the switches that feed it have their input off. Where a supply is off, so is
each pin that switches between it and another:

- **no path** starts, ends or passes there, and there are no checks. `sta_cut_arcs` gives the reason `off`;
- **an isolation cell** whose signal comes from a cell that is off is isolating: its enable has the
  value that makes it hold its output, from the library cell's function, or else from
  `-isolation_sense`. `sta_constants` shows these. A constant that gets to the enable goes first: from
  `set_case_analysis` on it or on a port or pin that drives it, or from a tie cell.

### sta_voltages

```
sta_voltages [-help] [-scenarios list] [-digits n] [-file name [-append]]
```

Prints, for each scenario, each supply's state in the mode's power state, its voltage for early and
for late analysis, and what said so. It is the first of these that there is:

1. the corner's: `create_sta_supply_voltage -corner sta_corner:slow -name VDDL -voltage 0.72`;
2. the mode's `set_voltage` for that supply, then the mode's `set_voltage` without `-object_list`,
   for power supplies only;
3. the nominal voltage in the mode's power state; where it gives only a range, its highest for early and
   its lowest for late analysis.

A switched supply that neither the corner nor a `set_voltage -object_list` names has the voltage of
its switch's input where they name that one, or where it has none itself. A supply that is off has no voltage. A name in 1 or 2 that no supply has is a warning
(`STA-UPF-012`).

**Each cell is timed with the library of its voltages:** the first of the corner's libraries whose
`voltage_map` has the voltage of each of the cell's power pins, to within 1 mV. So a corner for a
design with supplies of 0.9 V and 0.72 V needs the libraries of both:

```tcl
create_sta_corner -name slow -library_names {slow_0p9 slow_0p72}
create_sta_supply_voltage -corner sta_corner:slow -name VDD_AON -voltage 0.9
create_sta_supply_voltage -corner sta_corner:slow -name VDD_CORE -voltage 0.72
```

- A power pin whose voltage isn't known, or that the library gives none, fits any library. A cell
  with none known has the corner's first library with it, as without voltages.
- A cell that no library has at its voltages is an error (`STA-UPF-021`): the scenario isn't timed, unless a voltage exception
  names the cell (below).
- A power state's voltages are nominal. Where the corner's libraries are for others, such as 0.81 V
  for a slow corner of a 0.9 V supply, give the corner its own with `create_sta_supply_voltage`.
- `set_driving_cell` has the first library with the cell, or its `-library`, whatever the voltages.

**Between two libraries' voltages** a cell can be interpolated, but only where the error was measured:

```tcl
sta_analyze_voltage_scaling -libraries {slow_0p72 slow_0p80 slow_0p88}
sta_set_option voltage_scaling interpolate
create_sta_supply_voltage -corner sta_corner:slow -name VDD_CORE -voltage 0.76
```

A cell with no library at its voltages is then timed between the two next to them, if a voltage model
("Voltage models") has both, its range has the voltage, and they are no further apart than the model
was measured for. All the model's libraries have to be the corner's, with the contents they were measured
with. Otherwise it is still `STA-UPF-021`, and the message says what is missing.

- Delays and transition times are interpolated by the model's method, and moved to the safe side by its
  margin: up by `late_margin` for late analysis, down by `early_margin` for early. This goes for
  output currents (CCS) too.
- Setup, hold and other constraint times, capacitances and variation (LVF) are linear, with no margin.
- Limits (`max_transition`, `max_capacitance`, minimum pulse widths and so on) are the stricter of the two
  libraries'. `set_timing_derate`, depth derates and `create_sta_cell_variation` for a library cell are those of
  the library below.
- CCS noise currents aren't interpolated: for glitches (`sta_glitches`), such a cell holds its output as strongly
  as its steady-state resistances say, or else its transition tables, and a glitch isn't followed through it.
- The two libraries have to model the cell alike: with other arcs, tables or thresholds in one, it is `STA-UPF-021`.

`sta_voltages` counts the cells timed this way, by their voltage and libraries, with the margins.

**Third-party IP** often has libraries for few voltages, and its timing may not matter. A voltage exception lets a corner
time such cells with a library for another voltage:

```tcl
create_sta_voltage_exception -corner sta_corner:slow -cells {IP_*}
create_sta_voltage_exception -corner sta_corner:slow -instances {instance:u_ip}
```

- `-cells` has names of library cells, as globs. `-instances` has cells, or blocks for every cell in them.
- Such a cell has the library for its voltages where there is one, and otherwise the nearest, as it is: nothing is
  interpolated or scaled. Nearest is where the largest difference at one of its power pins is the smallest, then where the
  differences add up to the least, then the first of the corner's libraries.
- It keeps its supply, and is off when that is.
- Every other cell without a library for its voltages is still an error.
- Paths into and out of the cell are still timed, with the wrong voltage's delays and checks. `set_false_path` takes them out.
- `sta_voltages` counts the cells timed this way, with their supply's voltage and the library's, and
  `sta_audit -only other_voltage` lists them. `sta_explain_delay` says it of a cell. SPICE decks have the supply's voltage, so a
  comparison with SPICE has the difference between the two in it.
- A name that matches nothing in the design is a warning (`STA-UPF-028`).
- A missing level shifter at the cell doesn't stop timing (`STA-UPF-025`, below); `sta_audit` still lists it.

**A net between two voltages**, from a driver at 0.9 V to a load at 0.72 V for example, is measured where the
load's thresholds are: it passes half of 0.72 V at 40 % of the driver's swing, so a rising edge arrives earlier
there than at a load of 0.9 V, and a falling one later. This goes for the delay, the transition time, crosstalk's
part of both, and the capacitance the receiver's tables give (CCS). `sta_explain_delay` says where the
threshold is, and `sta_voltages` counts such connections.

- Both supplies' voltages have to be known. Grounds count too, and are 0 V where nothing says.
- A level shifter whose input has the same supply as its output takes its input's swing as it comes: its library
  was made with it.
- Where the driver's swing ends before the load's upper transition threshold, the transition is measured
  up to 95 % of the swing.
- A driver that never takes its load past the delay threshold, such as 0.72 V into half of 1.8 V, is an error
  (`STA-UPF-025`): the scenario isn't timed. A level shifter is missing there. A net delay that you give
  for the connection, or an ideal net, is used as it is. At a cell that a voltage exception names it is no error: the net is
  measured where the driver's swing ends.
- `sta_glitches` compares a glitch with what the load's library or its supply allows, in volts, as before.

## SDC

Each mode's SDC runs in its own Tcl interpreter (`sta_sdc_<mode>`), where every SDC
command STA knows is defined. Tcl itself (`set`, `expr`, `foreach`, `proc`,
`source`, …) works as usual, and LE's own commands in the main interpreter
(`get_nets`, `get_pins`, …) are untouched: SDC's `get_*` commands exist only inside
the mode's interpreter (STA-031). An option may be shortened to any unique prefix
(`-cap` for `-capacitance`); an ambiguous one is error `STA-SDC-003`. Numbers are in
the mode's units (`set_units`).

### sta_read_sdc

```
sta_read_sdc [-help] [-mode mode] [-echo] [-continue_on_error] file
```

Reads an SDC file (a `.gz` file is decompressed first) into a mode, making the mode
(default `default`) if it doesn't exist, and links the design first (`sta_bind`). The
whole file is one undo step, and all or nothing: on an error, reported as
`STA-SDC-016` with the file and line, nothing it did is kept. The file's
`sdc_version` variable (1.1 to 2.2; absent means 2.2) is kept in the mode, and an
option newer than it warns (`STA-SDC-010`). Each constraint keeps its `file:line`.

| Option | |
|---|---|
| `-mode mode` | The mode to read into |
| `-echo` | Print each SDC command as it runs |
| `-continue_on_error` | Report an SDC command that fails (`STA-SDC-017`) and go on; the rest is kept. A command that isn't SDC's (`STA-SDC-001`) stops the file all the same |

The file may use Tcl, and the commands and options of SDC 1.1 to 2.2 listed below, and nothing
else. To change or delete constraints that have been read, use the generated `update_sta_*` and
`delete_sta_*` commands; to search the design by its properties, Layout Engine's `get_*` commands
with `-filter`.

### sta_sdc_eval

```
sta_sdc_eval [-help] [-mode mode] script
```

Runs a script in a mode's interpreter (making the mode if needed) and returns its
result: one undo step, all or nothing. Variables and procs it defines stay there.

### sta_write_sdc

```
sta_write_sdc [-help] [-mode mode] file
```

Writes a mode's constraint objects (default mode: `default`) as canonical SDC 2.2 and
returns the file name. The file starts with `set sdc_version 2.2` and a `set_units` in
the mode's units, then has one command per constraint object (two for the level-shifter
rule), in the order they were made, with their current values (`update_sta_*` edits
included). Objects are named in full from the top with `get_*` and `/`
(`[concat …]` when a constraint has several kinds); values are in the mode's units.
`sta_read_sdc` reads it back to the same constraints, so writing again gives the same
file. Not written: `set_hierarchy_separator` and `current_instance` (names are full),
and a path group no `group_path` refers to any more.

### General SDC commands

| Command | |
|---|---|
| `set sdc_version 2.2` | A variable, not a command, checked after the file |
| `set_units ?-time u? ?-capacitance u? ?-resistance u? ?-voltage u? ?-current u? ?-power u?` | The units of the mode's numbers, such as `ps`, `1ns`, `fF`, `kohm`, `mV`, `uA`, `nW` (default ns, pF, kohm, V, mA, mW). Kept in the mode |
| `set_hierarchy_separator sep` | `/` (default), `@`, `^`, `#`, `.` or `\|` |
| `current_design ?name?` | With a name, checks that it is the linked design and records it; returns the current design's name |
| `current_instance ?path?` | Makes names relative to a hierarchical instance: a path relative to the current one, from the top if it starts with the separator, `..` for the parent; none for the top. Returns the instance's full name |

### Objects

The `get_*` and `all_*` commands return a Tcl list of LE tokens
(`instance:u1/u2`, `pin:u1/A`, `port:clk`, `net:n1`, `liberty_library:LIB`,
`liberty_cell:LIB/CELL`, `liberty_pin:LIB/CELL/PIN`), so a result also works with
LE's own commands (`get_properties`). Netlist objects come from the linked design
(error `STA-SDC-021` without one).

| Command | |
|---|---|
| `get_cells ?options? ?patterns?` | Leaf and hierarchical instances |
| `get_pins ?options? ?patterns?` | Leaf pins (`u1/A`) and hierarchical instances' pins |
| `get_nets ?options? ?patterns?` | Net segments: a net at each level of hierarchy it crosses is a segment with its own name (`u_mid1/n1`) |
| `get_ports ?options? ?patterns?` | The top design's ports (whatever the current instance) |
| `get_libs`, `get_lib_cells`, `get_lib_pins` | Loaded libraries, `LIB/CELL` (or `CELL` in any library), `LIB/CELL/PIN` (or `CELL/PIN`) |
| `all_inputs`, `all_outputs` | Input (or output) and inout ports |
| `all_registers ?-cells? ?-data_pins? ?-clock_pins? ?-async_pins? ?-output_pins? ?-level_sensitive? ?-edge_triggered? ?-master_slave? ?-clock c\|-rise_clock c\|-fall_clock c?` | Leaf flip-flops and latches (not clock gates), all or those triggered by a clock (on its rising or falling edge: a rising-edge flop behind an inverter is a `-fall_clock` one), or their pins of a role: clock (a `clock` pin, or the related pin of an edge or check arc), data (constrained by setup or hold), asynchronous (preset, clear, recovery, removal) and outputs |

Options of the `get_*` commands:

| Option | |
|---|---|
| `patterns` | Names or globs; none means `*`. A pattern is a path from the current instance (`current_instance`), or from the top if it starts with the separator. A glob's `*` stays within one hierarchy level. A bus bit (`{d[3]}`) is found by its name first |
| `-hierarchical` | Cells, pins and nets: match against the name relative to every level below the current instance (`-hier u_ff` finds every `.../u_ff`) |
| `-hsc sep` | Cells, pins and nets: the hierarchy separator for this command's patterns |
| `-regexp` | Patterns are regular expressions, anchored at both ends; they may cross levels |
| `-nocase` | Case-insensitive |
| `-of_objects objects` | Cells, pins and nets: those related to these objects, instead of patterns: cells of pins or nets; pins of cells or nets; nets of cells, pins or ports |

A pattern that matches nothing warns (`STA-SDC-028`).
Exact names (no glob, no `-regexp`, `-hierarchical` or `-nocase`) are hashed
lookups.

**Implicit objects.** A constraint's object argument may give names instead of
tokens; each is looked up exactly, from the current instance, as a port, then a
pin, a cell, a net, then a library object, keeping the classes the argument takes.
A name of two classes uses the first and warns (`STA-SDC-024`).

### Clocks

Each command makes objects of the clock classes in its mode (`OBJECTS.md`).
Values are in the mode's units. A command that sets what an earlier one set on the
same objects with the same qualifiers (`-rise`, `-min`, `-setup`...) replaces it, so
the mode holds the effective constraints; `get_sta_*`, `update_sta_*` (with the same
checks) and `delete_sta_*` work on them, with undo. What they mean for clock arrivals is
under "Where clocks go", "Where data goes" and "How slack is worked out" below.

| Command | Options |
|---|---|
| `create_clock` | `-period p` (required), `-name n` (else the first source's name; required for a virtual clock, which has no sources), `-waveform {rise fall ...}` (an even number of increasing edges within one period; default `{0 p/2}`), `-add` (keep other clocks on the same sources; without it they are replaced, `STA-SDC-034`), `-comment`, sources (pins, ports). A clock of the same name is redefined |
| `create_generated_clock` | `-source pin` (the master pin, required), one of `-divide_by n`, `-multiply_by n` (with `-duty_cycle percent`) or `-edges {e1 e2 e3...}` (odd count, 3 or more, increasing master edge numbers; with `-edge_shift {s1 s2 s3...}`, one per edge), `-invert`, `-preinvert` (2.2: invert the master first), `-master_clock clk`, `-combinational`, `-name`, `-add`, `-comment`, sources. When the master clock is known (`-master_clock`, or the clock on the master pin) the period and waveform are derived and stored: divide by N keeps the master's rising edge and falls N/2 master periods later (the master's waveform for N = 1); multiply by M divides the period and rising edge by M, with the master's duty cycle unless `-duty_cycle`; edges take the master's edge times (edge 1 is its first rising edge) plus the shifts; `-invert` then swaps the edges |
| `set_clock_latency` | `-source` (source latency; else network), `-early`/`-late` (with `-source`), `-rise`, `-fall`, `-min`, `-max`, `-clock clocks` (for latency on pins), `-dynamic jitter`, delay, objects (clocks, pins, ports) |
| `set_clock_uncertainty` | uncertainty with clocks or pins, or between clocks with `-from`/`-rise_from`/`-fall_from` and `-to`/`-rise_to`/`-fall_to` (both needed, not with objects); `-setup`, `-hold`, `-rise`, `-fall` |
| `set_clock_transition` | `-rise`, `-fall`, `-min`, `-max`, transition (not negative), clocks |
| `set_propagated_clock` | clocks, pins, ports |
| `set_clock_groups` | one of `-asynchronous`, `-logically_exclusive`, `-physically_exclusive`; `-group clocks` (repeated); `-allow_paths` (with `-asynchronous`); `-name` (else `clock_groups_<sequence>`; the same name replaces); `-comment` |
| `set_sense` | one of `-positive`, `-negative`, `-stop_propagation`, `-pulse rise_triggered_high_pulse\|rise_triggered_low_pulse\|fall_triggered_high_pulse\|fall_triggered_low_pulse`; `-type clock\|data` (`data` only with `-stop_propagation`, `STA-SDC-039`); `-clocks clocks`; pins. `set_clock_sense` is SDC 1.7 to 2.0's name for it, without `-type` |
| `set_ideal_network` | `-no_propagate`, pins, ports, nets. The later command says whether an object it names has `-no_propagate` |
| `set_ideal_latency`, `set_ideal_transition` | `-rise`, `-fall`, `-min`, `-max`, value, pins, ports |
| `set_clock_gating_check` | `-setup`, `-hold`, `-rise`, `-fall`, `-high` or `-low`, objects (clocks, pins, cells; none for the whole design). A margin not given keeps the one set before. See "Clock gates" below |
| `set_min_pulse_width` | `-high` or `-low`, value, objects (clocks, pins, cells; none for the design). `sta_paths` and `sta_clock_pulses` check it |
| `set_max_time_borrow` | value, objects (clocks, pins, cells) |
| `set_clock_jitter` | 2.2: `-clock clocks`, `-cycle c` and/or `-duty_cycle d`; later settings for the same clocks merge |
| `get_clocks` | `-regexp`, `-nocase`, patterns |
| `all_clocks` | |

#### Where clocks go

SDC leaves some of this to the tool; these are STA's choices.

- **Path.** A clock starts at its sources and goes through nets and combinational and
  three-state arcs, each edge by the arc's sense: an inverter swaps rise and fall, an XOR
  or a mux's select makes both. It stops at register, latch and clock-gating clock pins
  (going on through an integrated clock-gating cell), and where another clock is defined;
  `-add` clocks share a source. Where it leads to no clock pin and no generated clock
  (a register's `D`, an output port), it is data.
- **`set_sense`** on a pin keeps only the edges with that sense from the clock's source
  (`-positive`, `-negative`), or both edges of a pulse launched by one clock edge
  (`-pulse`); a sense the clock can't have there is ignored (`STA-SRC-007`).
  `-stop_propagation` stops the clock before the pin, which no longer has it.
- **Ideal clocks** have no cell or wire delay. A clock pin's arrival is the source latency
  plus the network latency (`set_clock_latency` without `-source`) for the transition at
  that pin. A latency on a pin replaces the clock's for the clock pins after it. Slews are 0
  inside the network and `set_clock_transition`'s at clock pins.
- **Propagated clocks** use computed delays and slews, from the source or from the pin
  `set_propagated_clock` names, including a clock port's driving cell or drive
  resistance; network latency isn't used. When a clock or pin has both settings, the
  later one counts. A generated clock doesn't inherit it from its master.
- **Early and late.** `-early`/`-late` say which bound a source latency is; without them
  `-min` is early and `-max` late. If all four are given, the smaller early and larger
  late values are used. A case never set is 0. `-source` on a pin applies to the clocks
  defined there and wins over the clock's (elsewhere `STA-SRC-009`). `-dynamic` is the
  part of a source latency that differs from cycle to cycle: see "Clock reconvergence pessimism".
- **Generated clocks.** The master is `-master_clock`, else the clock reaching the
  `-source` pin (case analysis can leave one of a mux's clocks); if several do, choose with `-master_clock`: without it the command
  fails when they are defined on that pin (`STA-SDC-056`), and when they only turn out to reach
  it later, the generated clock has no edges (`STA-SRC-003`, an error). Another generated
  clock on the same source replaces the first if both have the same master; with another
  master, or one not known yet, it needs `-add` (`STA-SDC-057`), unless it redefines a clock
  of its own name there. The waveform is derived
  again whenever the master changes. The source latency, unless set, is the
  master's arrival at the `-source` pin plus the delay from there to the generated clock's
  own source: through registers for a clock slower than its master, through combinational
  cells otherwise or with `-combinational`, or the other kind when there is no such path.
  An ideal master adds no delays, only its network latency where it enters the register; the
  generated clock's own network latency comes on top. So after
  `set_clock_latency 0.5 [all_clocks]` registers on the master get their clock at 0.5 and those
  on a clock divided from it at 1.0: give a divided clock only the latency after the
  divider, or `set_clock_latency -source` to replace what comes from the master. A clock
  whose master can't be found (`STA-SRC-001`), or that is its own master through others
  (`STA-SRC-002`), has no edges and times nothing.

#### Where data goes

- **Starts.** Data starts at registers' and latches' outputs, when the clock gets to their
  clock pin (a latch: when it opens); at ports and pins with an input delay; and where a
  clock turns into data. With `time_unconstrained_data`, inputs without an input delay
  and black boxes' outputs start too, at 0 and with no clock.
- **What merges.** At each pin STA keeps the earliest and latest rise and fall for each
  clock edge data was launched by, apart from the clock itself used as data. Slews
  are the worst of everything that arrives, whichever clock it is from.
- **Input delays** count from the clock's edge plus its source latency (the worst over
  its sources) and, for an ideal clock, its network latency: `-source_latency_included` and
  `-network_latency_included` leave those out. A propagated clock's network latency isn't
  added: its network ends at the registers inside. With `-reference_pin` the delay counts from when the
  clock gets to that pin instead; it is an error if it doesn't get there, or if the
  delay has no `-clock` (`STA-SRC-015`). The port's drive adds its delay. A case that isn't given
  (`-min` when only `-max` is) isn't timed. On a pin inside the design, an input delay adds
  a start to what already arrives there. On a pin where a clock is defined it is
  ignored (`STA-SRC-013`). `-level_sensitive` is recorded, not used yet.
- **A clock used as data** has computed delays from where it leaves the clock's network, even
  when the clock is ideal, and no network latency. `set_sense -type data
  -stop_propagation` ends it at a pin; other data goes on (`STA-SRC-016` when there is no such
  clock there). Only the clocks leave a pin where a clock is defined.
- **Preset and clear arcs** (a register's asynchronous set or reset pin to its output) aren't
  timed unless the option `async_pin_to_output_paths` is on. Off, a reset counts neither in
  when data arrives at the output nor in the output's slew. On, it counts in both: data goes on
  through the pin, and a slow reset worsens the output's slew, even one with no input delay.
  Recovery and removal are checked either way. No clock goes on through them as a clock. A
  register that resets itself is then a combinational loop (`STA-GRF-005`).
- **Through a latch's `D` to `Q`** only while the latch is open: see "Latches".
- **`set_ideal_latency`** adds to data arrivals at that pin, on ideal nets only (elsewhere
  `STA-SRC-017`).

#### How slack is worked out

- **Endpoints.** Pins with a Liberty setup, hold, recovery or removal check whose clock
  pin a clock gets to, and ports and pins with an output delay. Setup and recovery take the latest
  data arrival and the earliest arrival of the capturing clock; hold and removal the earliest data
  and the latest clock. The library's time is looked up at the data's and the clock's slews, from
  the corner's late libraries for setup and early ones for hold. A scenario with
  `setup` or `hold` off leaves those checks out.
- **Which edges.** Data launched by an edge is caught by the first edge of the capturing
  clock's kind that comes strictly after it: the setup check uses the closest such pair over the two
  clocks' common period. For hold, data launched by an edge must not be caught by a capture edge at
  or before it: the closest such pair counts. One clock and one kind of edge gives one period for
  setup and 0 for hold. Edges within a millionth of the shorter period are the same edge. When the
  common period has more edges than `clock_lcm_limit`, only one launch period is
  looked at, which can miss the closest pair (`STA-SRC-021`).
- **Output delays** count back from the clock's edge plus the same latencies as an input
  delay's (`-source_latency_included`, `-network_latency_included`, `-reference_pin`):
  data must arrive `-max` before it, and no earlier than `-min` before it. Only the
  cases given are checked. One without `-clock` checks nothing (`STA-SRC-022`).
  `-level_sensitive` is recorded, not used yet.
- **Data against data.** `set_data_check` checks when data gets to its `-to` pin against when
  other data gets to its `-from` pin, which stands for the clock pin; Liberty's
  `non_seq_setup_...` and `non_seq_hold_...` do the same between two pins of a cell. Setup: the
  latest data must come the value before the earliest other data that the same clock edge
  launches (between clocks, the last of the other clock's edges up to that one). Hold: the
  earliest data must come the value after the latest other data of one period before that.
  `set_multicycle_path -hold -1 -to` the pin makes it the same edge's. Without `-setup` or
  `-hold` it is for both. `-clock` counts only what that clock launches at the `-from` pin; a
  clock that itself gets there counts too. On the same pins and transitions, with the same
  `-clock` or none, the later command counts. A clock path that both ways share still counts as
  early and late: these checks get no credit for it. A check where no data of a clock gets to
  one of the pins is left out (`STA-SRC-022`).
- **Clock gates.** Where data meets a clock in a plain cell that passes the clock on to clock
  pins, the data must hold still while it matters: from when the clock opens the gate until it
  closes it. The cell's function (with its constant inputs) says when: an AND-type gate is open
  while the clock is high, an OR-type one while it is low. Setup is against the next opening
  edge, hold against the closing edge before it: at an AND gate, data launched as the
  clock rises must come after the next fall. (Of several pulses in a period the longest counts.)
  Exceptions `-to` the clock's rise or fall mean the opening edge, for hold too.
  `set_clock_gating_check` gives margins; without it they are 0. For each margin the first of
  these that has one counts: the enable pin, the clock pin, the cell, the clock, the design.
  Derates don't scale them. `-high` (open while the clock is high) and `-low` on a pin or cell
  count before the function; on a clock or the design only where the function doesn't say
  (a mux, an XOR). A gate that needs one of them and has none isn't checked (`STA-SRC-022`).
  Integrated clock-gating cells have their library's checks and take no margins.
- **No-change checks.** Liberty's `nochange_high_low` and its like say that data has a pulse (the
  first word) around each pulse of the clock (the second). The transition that starts the data's
  pulse has a setup check against the edge that starts the clock's, and the one that ends it a hold
  check against the edge that ends that, as at a clock gate.
- **`set_clock_uncertainty`** makes both checks tighter. Between two clocks (`-from`, `-to`)
  it wins over one on a pin, and that over one on the capturing clock; among equals the later
  command counts. One on a pin holds for the clock pins after it (the largest where
  several ways meet), but not past a generated clock. `-rise` and `-fall` mean the capturing
  clock's own edge. Generated clocks don't take their master's.
- **`set_clock_jitter`** adds to that between edges of the one clock: `-cycle` for
  edges of the same kind whole cycles apart (so not to a check of an edge against
  itself), `-duty_cycle` for a rising edge against a falling one.
- **`set_timing_derate`** scales delays and checks: see "Timing derates".
- **`set_clock_groups`**: clocks in different groups aren't timed against each other, unless
  `-asynchronous` with `-allow_paths`. A single `-group` is apart from every other clock. A
  generated clock isn't in its master's group unless you name it.
- **Latches** are checked at the edge that closes them: see "Latches".
- **Path groups.** A path is in its capturing clock's group (of data against data, the clock
  that launches the other data); recovery and removal checks are in `auto_async`, and
  clock gates' checks, integrated or plain, in `auto_clock_gating`. `group_path` moves the paths it matches to its own group, also
  out of those two; `-name` with a clock's name is that clock's group, and `-default` is
  `auto_default`, where paths without a capturing clock are. No clock or `group_path` group
  can have one of these three names (`STA-SDC-059`).
- **Timing exceptions** (`set_false_path`, `set_multicycle_path`, `set_max_delay`,
  `set_min_delay`): see "Timing exceptions and path groups".
- **Unconstrained.** Data no clock launched, and pins no clock checks, have no slack, unless a
  `set_max_delay` or `set_min_delay` matches the path.
- **Shared clock paths** don't count both early and late: see "Clock reconvergence pessimism".

#### Latches

A latch passes data on while its enable is on. Data that comes after the latch opened
borrows time from the paths that start there: they start as late as the data came.

- **Which opening.** Data belongs to the latch's first opening strictly after the edge that launched
  it. Launched as the latch opens, or while it is open, it belongs to the next one, as for a flip-flop. With
  a period of 4 and the clock high from 0 to 2, data launched at 0 to a latch that is open while the clock is
  high must arrive by 6, borrows after 4, and mustn't arrive before 2. A `set_multicycle_path 0 -setup -to` the
  latch moves it to the opening before.
- **A path stops at the latch**, at `D`, and the next one starts there. So no exception with a `-from`
  before the latch and a `-to` after it matches. Data on a false path to the latch isn't borrowed for.
- **Slack at a latch** is the time left until the latest the data may come: when the latch closes, less setup and
  uncertainty, or the borrowing limit when that is earlier. A latch that borrows and could borrow more
  has positive slack.
- **`set_max_time_borrow`** limits how long after the latch opened (its enable's early arrival; without
  uncertainty) data may come. One on the latch's data or enable pin wins over one on the cell, and that over one on the
  enable's clock; of both pins', the smaller counts. It changes the check at the latch, not when the next path starts. On
  anything else it is ignored (`STA-SRC-029`).
- **The next path** starts when the data came, plus the delay from `D` to `Q`; or when the clock opens the latch, plus the delay
  from the enable, if that is later. Data that comes after the latch closed is a violation there, and starts
  the next path as if it had come when the latch closed, at the latest. For hold, paths start when the latch opens.
- **Loops of latches** are followed until nothing gets later. Where that takes more than
  `latch_max_iterations` passes, data still getting later counts as coming when the latch
  closes, with a warning (`STA-SRC-028`): never better than it should be. Latches in a row need only one pass, however many.
- **A latch held open** by a constant enable is a buffer: paths and clocks go through it. One held closed passes nothing.
- **`set_max_delay` to a latch** replaces the time until it closes, and has no borrowing limit. What the data borrows still
  follows the clocks.

#### Clock reconvergence pessimism

A check takes the launching clock late and the capturing one early (hold: the other way round).
Pins that both clocks' paths go through can't be both at once, so the path gets back
the difference between the late and the early arrival at the last pin the two share.
`shared_clock_credit` turns this off.

- **Where.** Between registers, on propagated clocks, and for hold checks as well as setup. The shared part goes back through
  a generated clock's master, unless the generated clock has a source latency of its own.
- **Source latency** set with `-early` and `-late` is shared too, also by ideal clocks. What
  `-dynamic` says of it is given back only when launch and capture are the very same edge, as in a
  hold check with no multicycle: it differs from one cycle to the next.
- **An ideal clock's network latency** is given back only when both ends are the same clock pin.
- **`shared_clock_credit_edges`.** `same`: the last shared pin where both clocks have the same
  transition. `either`: the last shared pin; where the transitions there differ, the smaller of the two
  differences.
- **Not given back:** paths from input ports and to output ports, clocks used as data, paths that start
  with time borrowed at a latch, what a borrowing limit doesn't leave, paths
  with `set_max_delay` or `set_min_delay` `-ignore_clock_latency`, and different clocks
  that only share a port.
- **Which slacks.** What a path gets back depends on its startpoint, so an endpoint's worst path can
  change. Every path `sta_paths` lists is exact, and so are each path group's worst slack and
  every endpoint with slack below `shared_clock_credit_below` before anything is given back (default 0:
  all violations). Other endpoints' slack may keep some pessimism; it is never better than it should be.

#### Crosstalk

With the option `crosstalk`, or in the scenarios whose `crosstalk` is set (`update_sta_scenario`), STA works out what a
net's neighbours do to its delay when they switch at the same time. It needs RC with
coupling capacitances (`read_spef`, `create_net_parasitics`, or an estimate before routing).

- **What it changes.** Late delays and slews get larger, by neighbours that switch the other way; early
  ones smaller, by neighbours that switch the same way. That is added to the net's delay at each load, and to the slew
  there. Setup slack and hold slack both get worse.
- **Which neighbours.** Each with at least `crosstalk_min_share` of the net's whole capacitance counts on its own, however many there are.
- **Small neighbours** have less than that. A long net has many of them, which add up, but they seldom all switch together. So they count
  as one, with as much of their coupling as a random number of them would have at three standard deviations, if each switched
  against the net (with it, for early delays) with the chance `crosstalk_small_chance`. That is all of it for a single one, and with a chance of 0.1 about 28 %
  of it for 24 alike. Only those that may switch at that time count. With a chance of 0 they are quiet, and with 1 all of them switch.
- **When.** Only neighbours that may switch while the net does, from their earliest and latest
  arrivals and clocks. Clocks that are asynchronous (`set_clock_groups -asynchronous`), have no common period within
  `clock_lcm_limit`, or are ideal may switch at any time. `crosstalk_any_time` says so of all neighbours.
- **Who doesn't count:** constant nets, clocks in `-physically_exclusive` groups, and what
  `create_sta_crosstalk_ignore` names. `-logically_exclusive` clocks do count: both run, and
  only the paths between them aren't real.
- **Before routing** an estimate can give a net's whole coupling without saying to what. It then
  counts as one neighbour that may switch at any time, as fast as the net itself. `coupling_cap_factor` is
  for timing without crosstalk; with it, the factor counts as 1.
- **Passes.** The deltas depend on when nets switch, and that on the deltas. STA starts without crosstalk and
  works them out again from each result, until no net's delay changes by 1 ps or more, or `crosstalk_passes` times.
- **Shared clock paths.** Neighbours may do something else in the next cycle, so crosstalk on the
  shared part of two clock paths is given back only when launch and capture are the very same edge.
- **A single path** switches each net at one time only. `path_recalc` takes that into account ("Paths timed on their own").
- **To look at it:** `sta_crosstalk_nets`, `sta_paths -columns crosstalk`, and `sta_explain_delay` for one net.

#### Constants and disabled arcs

- **Constants** come from `set_case_analysis`, `set_logic_zero`, `set_logic_one` and tie
  cells, and go forward through the cells' Liberty functions, but not through
  registers, latches or clock-gating cells. A value you set on a pin replaces the one its
  driver gives; `set_logic_dc` makes a pin unknown, so a constant stops there. A net with several
  drivers is constant when all of them that aren't turned off (three-state) agree.
- **What a constant blocks.** A constant pin has no arrivals, clocks included. An arc
  is off when its `when` is false, when its output no longer depends on its input (a
  mux's other data input), or when its three-state output is turned off. An XOR with one input
  constant keeps one sense. A check with a constant pin or a false `when` is off. Slews
  through arcs that are off don't count.
- `rising` and `falling` keep only that transition at the pin.
- **`set_disable_timing`** on a pin or port turns off every arc and net through it and its
  checks; on a cell, its arcs and checks, or those `-from` and `-to` name; on a library
  cell or pin, the same for every such cell, whichever library a corner takes it from.
- **Loops** that a constant or a disabled arc already breaks aren't broken anywhere else.

### I/O delays and environment

As for clocks, each command makes objects in its mode (`OBJECTS.md`). Where a
command takes `-rise`/`-fall` and `-min`/`-max`, a new setting on the same objects
replaces only the cases it covers: `-max` then `-min` keeps both, `-rise -min`
splits an earlier plain value into what's left of it, and a plain value replaces
all four. Values may not be negative (`STA-SDC-038`). Design-wide settings take
`[current_design]` (or the design's name) as their object.

| Command | Options and STA's choices |
|---|---|
| `set_input_delay`, `set_output_delay` | delay, ports or pins; `-clock clk` (one), `-clock_fall`, `-level_sensitive` (both need `-clock`), `-rise`, `-fall`, `-min`, `-max`, `-add_delay`, `-network_latency_included`, `-source_latency_included`, `-reference_pin pin`. Without `-add_delay` a delay replaces the objects' delays relative to any clock; with it, only those relative to the same clock edge. An earlier command that named other objects too keeps its delay on those (a list of more than 128 becomes several `StaIoDelay`s) |
| `set_load` | capacitance, ports or nets; `-min`, `-max`, `-rise`/`-fall` (2.2), `-pin_load`, `-wire_load`, `-subtract_pin_load` (a pin load and a wire load are separate settings) |
| `set_driving_cell` | ports; `-lib_cell cell` (or `LIB/CELL`; `-cell` is the older name), `-library`, `-pin` (default: the cell's only output), `-from_pin` (must have an arc to `-pin`), `-input_transition_rise`, `-input_transition_fall` (default 0), `-dont_scale`, `-no_design_rule`, `-clock`, `-clock_fall`, `-rise`, `-fall`, `-min`, `-max`. The cell and pins are checked against the loaded libraries (`STA-SDC-042`); `-multiply_by` isn't SDC's and is refused |
| `set_drive` | resistance, ports; `-rise`, `-fall`, `-min`, `-max` |
| `set_input_transition` | transition, ports; `-rise`, `-fall`, `-min`, `-max`, `-clock`, `-clock_fall` (only for arrivals from that clock edge, as for `set_driving_cell`) |
| `set_fanout_load`, `set_port_fanout_number` | value (an integer for the number), ports |
| `set_resistance` | resistance, nets; `-min`, `-max` |
| `set_max_transition` | transition, objects (design, clocks, ports, pins, cells); `-clock_path`, `-data_path`, `-rise`, `-fall` |
| `set_max_capacitance` | capacitance, objects; `-clock_path`, `-data_path` (2.2) |
| `set_min_capacitance`, `set_max_fanout` | value, objects |
| `set_case_analysis` | `0`, `1`, `zero`, `one`, `rising` (`rise`) or `falling` (`fall`), ports or pins; a new case on the same objects replaces the old |
| `set_logic_zero`, `set_logic_one`, `set_logic_dc` | ports or pins: case values 0, 1, and don't-care |
| `set_disable_timing` | cells, pins, ports, library cells or pins; `-from pin`, `-to pin` (pin names of the cells' library cells; cells only, `STA-SDC-043`) |
| `set_data_check` | value; `-from`/`-rise_from`/`-fall_from` and `-to`/`-rise_to`/`-fall_to` pins (both needed, `STA-SDC-044`), `-setup` or `-hold`, `-clock` |
| `set_timing_derate` | positive factor, objects (none: the design; cells, library cells, nets, pins); `-early`, `-late`, `-rise`, `-fall`, `-cell_delay`, `-net_delay`, `-cell_check`, `-clock`, `-data`, `-static`, `-dynamic`, `-increment`; 2.2: `-min_period`, `-min_pulse_width`, `-aocvm_guardband`, `-pocvm_guardband`, `-pocvm_coefficient_scale_factor`, `-pocvm_subtract_sigma_factor_from_nominal` (`STA-SDC-045`). A derate with the same options and objects replaces the old. With `-increment` the factor may be any number, and it adds to the earlier ones instead of replacing them. An empty list of objects is an error (`STA-SDC-058`). See "Timing derates" |

Wire RC comes from Layout Engine's own commands, and STA times whatever is there:
- `read_spef -rc_corner <corner> <file>` reads a SPEF file into an RC corner, made if it doesn't
  exist. `-path` reads a block's file below its instance.
- `write_spef -rc_corner <corner> <file>` writes one.
- `create_net_parasitics` and `update_net_parasitics` make or change one net's RC;
  `get_net_parasitics` finds it.

How delay calculation uses these (plan §5.7.2):
- **Loads.** A driver sees its net's wire capacitance and every other pin and port on
  it. `set_load` on a port is that port's pin capacitance (or its wire, with
  `-wire_load`). `set_load` on a net is the net's wire capacitance, replacing any
  `NetParasitics` (its resistance too); with `-subtract_pin_load` the pins'
  capacitance comes off it.
  `set_fanout_load` and `set_port_fanout_number` only count towards fanout limits.
- **Wire resistance.** A net whose `NetParasitics` has resistors is timed with them:
  - its driver's tables are looked up at an effective capacitance, less than the total
    because resistance shields the far end;
  - each load gets its own wire delay, and a slower transition than the driver's.

  RC that doesn't reach every pin of its net is an error (`STA-DLY-006`).
  `sta_explain_delay` shows the working.
- **Input ports.**
  - `set_driving_cell` runs the cell's arcs into its pin at the port's load, with
    `-input_transition_*` as the cell's input slew. The worst result is kept: the
    largest for `-max`, the smallest for `-min`. Its delay adds to the port's arrival.
  - `set_drive R` is an RC charge of the net's total capacitance: delay `R·C`, slew `R·C·ln((1−l)/(1−h))`, measured
    between the transition thresholds `l` and `h` (below).
  - `set_input_transition` gives the slew only.

  The three override each other per case; the latest wins. One set with `-clock` counts for
  arrivals from that clock edge, instead of the one without; the port's slew is the worst
  of those its input delays and clocks use.
- **Transitions are measured 10–90 %** by default: the `transition_lower_pct` and
  `transition_upper_pct` options set the measure for every transition you give (and,
  with STA's reports, every one it shows). Libraries' own tables keep their own
  thresholds and `slew_derate_from_library`. Ports' delay thresholds are 50 %.
- **Wire-load settings.** `set_wire_load_*` are recorded and written back, but timing
  doesn't use them: STA has no wire-load models (`STA-DLY-003`).

### Timing derates

`set_timing_derate` multiplies delays and library checks. SDC defines the options but not what
they mean together, so these are STA's choices:

- **What is derated.** `-cell_delay`: cell arcs; `-net_delay`: nets; `-cell_check`: setup, hold,
  recovery and removal times. With none of them, cell and net delays, not checks.
- **Early and late.** `-late` scales the latest arrivals and setup and recovery times, `-early` the
  earliest arrivals and hold and removal times; neither means both. So a setup check has late launch
  and data delays against an early capturing clock.
- **Clock and data.** `-clock` is the clock's network up to the register's clock pin, dividers of a generated
  clock included; `-data` everything from there on, starting with the register's own clock-to-output
  delay. A clock that leaves its network as data counts as data from there. Neither means both.
- **`-rise` and `-fall`** are the transition at the end of the arc, or of the data at a check.
- **Which one wins.** For a cell: its own derate, then its library cell's, the innermost hierarchical cell's
  around it, the next one's out, and the design's. For a net: its own, then the hierarchical cells' it is
  inside of (a net that leaves a block isn't inside it), then the design's. Among equals the later command
  wins. Each case (early or late, transition, clock or data, kind) is settled on its own: a cell's
  `-late -clock` derate leaves its data delays to the design's.
- **`-increment`** adds to the derate that wins (1 when there is none). Every increment that covers the
  object counts: a cell's, its library cell's, its blocks' and the design's. Two on the
  same object with the same options both count, so reading a constraint file again into the same mode
  adds its increments again: delete the mode's derates (`delete_sta_derate`) first.
- **Library cells** are matched by the corner's own library. When no derate names the cell in that library,
  one that names the same cell in another library counts.
- **`-static`** is every delay without crosstalk, and **`-dynamic`** what crosstalk adds to it (see
  "Crosstalk"), or takes from it in early analysis. With neither, a derate is for both.
- **Not derated:** latencies, uncertainty, input and output delays, `set_ideal_latency`, `set_max_delay` values, and the
  drive of an input port (`set_drive`, `set_driving_cell`). Negative numbers are multiplied like others.
- `sta_explain_delay` shows delays before derates; `sta_paths -columns derate` shows the factors.

STA gives an error instead of slack (`STA-SRC-019`), not a slack without them, for:
- `-min_period`, `-min_pulse_width` and `-pocvm_subtract_sigma_factor_from_nominal`;
- `-aocvm_guardband` with `aocv_enabled` off, or with `-cell_check`, `-increment`, `-static` or `-dynamic`;
- `-pocvm_guardband` and `-pocvm_coefficient_scale_factor` without statistical timing, both together, on
  nets, or with `-increment`, `-static` or `-dynamic`;
- derates on pins, `-net_delay` alone on leaf or library cells, and `-cell_delay` or `-cell_check` on nets;
- `-cell_check` with only one of `-clock` and `-data`;
- increments that bring a derate to 0 or less.

#### Derates by depth and distance

One derate for every path is too much for a long one: some of its cells are slower than expected and some are faster.
And cells far apart differ more than neighbours. With `sta_set_option aocv_enabled true` (advanced on-chip
variation) a delay's derate comes from a table by the path's depth, the number of cells it goes through, and its
distance, how far apart they are. SDC says nothing of this but for `-aocvm_guardband`, so these are STA's choices:

- **Which table.** The corner's own that name the cell (`create_sta_depth_derate -cells {INV_* LIB/BUF_X1}`), else the corner's for
  every cell, else the library's `ocv_derate` group for the cell. Of several of the corner's, the last made
  counts. Each case (early or late, transition, clock or data) is settled on its own. Nets have only the corner's (`-kind NET`).
- **What it does.** The table's value counts instead of the plain `set_timing_derate`, which still counts for what
  has no table, with a warning when cells have none (`STA-VAR-009`). `-aocvm_guardband` multiplies either, by the same rules as
  plain derates, and `-increment` is added after that. Checks and crosstalk have plain derates only.
- **Depth.** Each cell counts 1, or its Liberty `ocv_arc_depth`. Data counts from the register that launches it, which counts too, and a clock
  from its source; a generated clock counts from its own. A path that goes on from an open latch counts from the latch.
- **Distance** is the diagonal of the box around the lower left corners of the path's cells, in
  microns, with the register at its end. Cells without a location are left out; for a path with none placed it is
  `aocv_default_distance`. When a table goes by distance, a warning says how many have none (`STA-VAR-011`).
- **Of all paths through a cell**, the smallest depth counts, and a box around everything any of
  them may go through. So no path gets less derate than its own cells ask for, and most get more, as long as derates fall with
  depth and grow with distance. False paths count like others. Each cell has one derate for clocks and one for data, which is also what
  clock reconvergence pessimism is taken back by.
- **Between a table's points** values are in proportion, and outside them the nearest one's.
- **Statistical timing** allows for the same variation, so it doesn't turn itself on with `aocv_enabled`, and `statistical_timing on`
  is an error then (`STA-VAR-008`).
  With no table for any cell of the design it is an error too (`STA-VAR-007`).
- The estimate of a resize in the C++ API keeps the cell's derates as they are.
- **To look at it:** `sta_depth_derates`, and `sta_paths -columns derate`.

```tcl
create_sta_depth_derate -corner sta_corner:default -early_late LATE -depths {1 2 4 8} -distances {0 500} \
    -values {1.12 1.14  1.09 1.11  1.06 1.08  1.04 1.06}
create_sta_depth_derate -corner sta_corner:default -early_late EARLY -part CLOCK -depths {1 4} -values {0.92 0.96}
sta_set_option aocv_enabled true
sta_depth_derates -count 20
```

#### Cells as current sources

A cell whose library has output currents (CCS: `output_current_rise`, `output_current_fall`) is timed as
a current source instead of by its delay tables. Reading such a library is enough. `STA-DLY-011` then says how
many cell arcs are timed so and how many by their tables. A whole design takes several times as long to time as
with the tables: `sta_set_option delay_calc_model nldm` goes back to those for every cell, and
`liberty_read -skip ccs` leaves the currents out of memory too. How they are used:

- **The output is a waveform.** Its voltage is followed through the transition: the load takes charge,
  the wire holds part of it back, and the library's currents say how fast more comes. Into one
  capacitance that gives the delay tables' values, to within the library's own accuracy. Behind a long
  wire, transitions can be much slower than the tables give, because the end of the transition
  waits for the wire.
- **Wires get that waveform** instead of a straight ramp.
- **Receivers' capacitances** (`receiver_capacitance1_*`, `receiver_capacitance2_*`) replace their pins',
  the first until the output passes its delay threshold and the second after it. They go by the
  transition that arrives, and for an arc's own tables by what the receiver drives. A receiver's arcs count
  before its pin; of several, the largest late and the smallest early. A net with
  `set_load -subtract_pin_load` has its pins' capacitance in the value given, so receivers
  change nothing there.
- **One model of each library.** Libraries often come as a file each for delay tables (NLDM), currents (CCS) and variation (LVF).
  Read one of them: those with currents or variation have the delay tables too. When a cell of the design is in two of a
  corner's libraries and only one has currents, or variation, there is no slack (`STA-DLY-012`), whichever
  `delay_calc_model` is set. Different corners may use different ones (`-library_names`), and a corner may have the same
  cells for several voltages, processes or temperatures: then the first of its libraries counts.
- **A library with both** currents and variation gives its cells both: delays from the currents, and deviations from the LVF tables.
  So do two libraries for different cells, such as CCS memories among LVF cells: each cell has what its own library has. A cell
  timed by its tables sees a CCS receiver's plain pin capacitance. Give the memories a deviation, or they count as exact:
  `create_sta_cell_variation -corner c -ratio 0.05` is only for arcs without LVF tables, and `set_timing_derate -late -cell_check 1.05
  [get_cells mem*]` is for their setup times (`-early` for hold).
- **Arcs without currents**, such as those of a memory whose library has only tables, are timed by their tables.
  `sta_audit -only cell_without_currents` lists the cells. When every cell should have currents,
  `sta_set_option delay_calc_model ccs` makes those that don't a warning (`STA-DLY-010`).
- **Still by tables or as ramps:** transitions into the next cell's tables are single numbers, not
  waveforms; crosstalk takes drivers as ramps; and limits (`sta_limits`) use the pins' capacitances.

`sta_explain_delay` shows how a delay was worked out.

### Overriding delays, transitions and checks

Gives a delay, a transition time or a library check's time in one scenario instead of the
calculated one, or adds to it:

```
create_sta_delay_override -scenario s -kind NET -from pin:u1/Z -to pin:u2/A -value 0.12
create_sta_delay_override -scenario s -kind CELL -from pin:u1/A -to pin:u1/Z -rf RISE -min_max MAX -add true -value 0.02
create_sta_transition_override -scenario s -pin pin:u1/Z -value 0.15
create_sta_check_override -scenario s -check SETUP -from pin:r1/CK -to pin:r1/D -value 0.05
```

`s` is a scenario (`sta_scenario:default` once timing has made it). A top port at the end of a
net is `-from_port` or `-to_port`, and `-port` for a transition. `-rf` and `-min_max` limit one to a
transition (at the delay's end, or of the check's data) and an analysis; both by default. Their
other fields are in `OBJECTS.md`. They are saved, undoable, and changed and removed with the generated
commands: `update_sta_delay_override $d -value 0.1`,
`delete_sta_delay_override [get_sta_delay_overrides -of $s]`.

- **What they can be of.** A cell's arc from an input to an output, a net from its driver to one of its
  loads, wherever they are in the hierarchy, and a check that the library has. Anything else is
  refused (`STA-SCN-013`), so read the libraries first. One whose arc an edit takes away later is
  left out with a warning (`STA-DLY-009`), and counts again when the arc is back. An overridden cell
  delay is for every arc between the two pins, whatever its condition.
- **Instead or added.** Without `-add` the value replaces the calculated one, and the last one
  made for a case counts. Every `-add` value is added, whatever the order they were made in,
  and also to a value given.
- **Derates** scale a value given as they do the calculated one. What is added isn't derated.
- **Crosstalk** comes on top of an overridden delay.
- **A delay** changes no transition: give that too if it should. It counts on ideal nets too, but not
  in the network of a clock that isn't propagated.
- **A transition** is what the next cells' delays and checks are looked up with. At a driver, it also
  sets out along the net. It wins over `set_input_transition` and `set_ideal_transition`.
- **Reports.** `sta_paths` has "override" in the Properties column of a cell or net with one, and after
  the check's name; `sta_explain_delay` shows the values.

### Statistical timing

In statistical timing a cell's delay has a standard deviation as well as a mean, and each path's slack is the
mean slack less `statistical_sigmas` (3) standard deviations of it. It turns itself on: reading a library with LVF
tables of cells' delays is enough, for the corners that use it, and so is a `create_sta_cell_variation` for a corner. `STA-VAR-012`
then says so. `sta_set_option statistical_timing off` makes every delay exact again, and `on` makes it an error when
nothing says how cells vary. SDC says nothing of this, so these are STA's choices:

- **How much a delay varies.** The library's LVF tables (`ocv_sigma_cell_rise` and `ocv_sigma_cell_fall`, for early
  and late), at the arc's own input transition and load. An arc without them varies by a ratio of its delay, which you
  give the corner: `create_sta_cell_variation -corner c -ratio 0.05`, for some cells with `-cells {INV_* LIB/BUF_X1}`,
  and with `-early_late` and `-rf` for some delays only. A variation that names the cell counts instead of those for
  every cell; of several, the largest ratio counts. Setup, hold, recovery and removal times vary where the library has
  LVF tables for them. Input and output delays don't vary, nor does a net but for the transition that comes into it;
  a port's `set_driving_cell` does. A delay or check you override keeps its deviation: that of the LVF table, or
  the ratio of the value you give. What an override adds doesn't vary.
- **Transitions vary too.** A cell that is late also has a slower transition, which makes the next cells later. A cell's transition
  has the deviation of the library's tables (`ocv_sigma_rise_transition` and `ocv_sigma_fall_transition`, or `ocv_std_dev`), or the cell's ratio
  where its delay goes by a ratio, and deviates in step with the delay. The next delay, of a net or a cell, varies with it by as much as
  that delay grows with the transition into it, and so on down the path. Compared with Monte-Carlo circuits of chains of cells,
  a path's deviation comes out a tenth to a half too small without this. `sta_set_option statistical_transitions
  false` leaves it out. Where a delay gets shorter with a slower transition, it is taken not to vary with it. A transition that is given
  (`set_input_transition`, `set_ideal_transition`, an override), or whose library has a table for the delay but none for the transition,
  doesn't vary. Setup, hold, recovery and removal times don't vary with the transitions at the check, and
  `-pocvm_coefficient_scale_factor` scales a delay's whole deviation, not that of the transition after it.
- **What nothing is said of is exact.** Cell arcs with neither a table nor a ratio, such as those of a memory whose library has no
  LVF tables, count as exact, with a warning (`STA-VAR-002`); so do setup, hold, recovery and removal times without LVF tables
  (`STA-VAR-013`), which no ratio is for. `sta_audit -only cell_without_variation` lists the cells. With `statistical_timing on`, there is no slack
  when neither the libraries nor the corner say anything of any cell of the design (`STA-VAR-001`).
- **Along a path** means add up, and so do the squares of the deviations: each cell varies on its own.
- **Means that shift and uneven tails.** Where a library also has moments (`ocv_mean_shift_*`, `ocv_std_dev_*` and
  `ocv_skewness_*` tables, of delays or of setup, hold, recovery and removal times), they count, as `STA-VAR-014` says;
  `sta_set_option lvf_moments false` leaves them out. The mean shift is part of the delay. `ocv_std_dev` counts instead of
  `ocv_sigma`. The third moments (the cubes of `ocv_skewness`) add up along a path as the squares of the deviations do, and
  with n for `statistical_sigmas` and s for the skewness of the slack, the slack is its mean less n + s(n² − 1)/6 deviations
  (Cornish-Fisher): more where the longer tail is towards less slack, less where it is the other way. With n of 1 or less
  skewness doesn't count. The skewness of each delay and check counts up to 2.35n/(n² − 1) either way, 0.88 for n of 3, and never more
  than 1, as the formula fails beyond it; `STA-VAR-015` says how many delays have 1 or more. For paths of several cells this is within about 1 % of the real distribution; for one
  very uneven cell it can be some 5 % off. A delay or check you override is taken as the mean, with nothing added.
- **Shared clock cells** move both clocks alike. With `shared_clock_credit`, the deviation of the cells both clocks go through,
  up to the last pin where they have the same edge and transition, is left out.
- **Where paths meet** STA keeps the worst mean and the largest deviation, which may be two paths'. An endpoint
  whose slack comes out below `shared_clock_credit_below`, or that may be the worst of its group, then gets the exact slack of its
  worst path; the others' is never better than it really is, and may be worse. `sta_paths` always shows exact
  slacks. For a clock with several ways to a pin, the way with the worst arrival at `statistical_sigmas` counts.
- **Derates.** A plain `set_timing_derate` scales the mean only, `-pocvm_coefficient_scale_factor` the deviation
  only, and `-pocvm_guardband` both, on top of the plain derate. The two are settled by the same rules as
  plain ones ("Timing derates"), for cell delays and, with `-cell_check`, checks.
- **Open latches.** Data goes on from a latch as late as it may come, at `statistical_sigmas`, and what comes after
  counts from there. Where paths meet before the latch, that is the worst mean with the largest deviation.
- **Pulse widths** lose the deviation of both their edges, and skews between clock pins grow by it. With crosstalk, nets may switch as early and as late as their
  drivers may.
- **Tables by distance.** Where a library has a table for how far apart a path's cells are (`ocv_derate_distance_group`), it counts: it multiplies
  the cell's delay and its deviation, on top of plain derates and guardbands, for cells on paths but not for nets or checks. The
  distance is that of "Derates by depth and distance": the diagonal of the box around all paths through the cell, from the cells' placements, or
  `aocv_default_distance` where none is placed (`STA-VAR-011`). With `path_recalc` a path gets its own distance. The corner's
  `StaDepthDerate` tables don't count here.
- **To look at it:** `sta_paths -columns sigma`; the slack's lines have the deviations, and the skewness on its own.
  `sta_explain_delay` shows the mean shift in a delay.

```tcl
create_sta_cell_variation -corner sta_corner:default -ratio 0.05
create_sta_cell_variation -corner sta_corner:default -cells CKBUF* -early_late LATE -ratio 0.03
sta_paths -columns sigma
```

### Paths timed on their own

Where paths meet, STA goes on with the worst transition of them all, so a path that comes there fast gets the delays of
a slow one, and a net's crosstalk is that of the worst time any of them switches it. Its slack is safe but may be worse than it
really is. With `path_recalc`, an option and a flag of
`sta_paths` and `sta_run`, paths are timed again with what they have on their own:

| `path_recalc` | |
|---|---|
| `off` | Nothing is timed again. The default |
| `listed` | The paths are chosen by their slack as it is without this, then timed again and sorted by what comes out. Fast, but a path that isn't in the list may now be worse than one that is |
| `worst` | Paths are timed again until none that is left can be worse: these are each endpoint's worst paths by their own slack. It takes longer the more paths come close together |

- **What changes:** each cell and wire of the data path has the transition that comes down this path, and the check at the end the
  path's own transition too. With `aocv_enabled` the cells' derates are for the path's own depth and distance, and in statistical
  timing the deviations are those at its own transitions.
- **Crosstalk** is that of the time this path switches each of its nets, and of its own transition there. The neighbours may switch
  at any time they do in the whole design. This often takes away a third to a half of a path's crosstalk, and more paths then come close
  together, so `worst` takes longer than without crosstalk.
- **What stays:** the clocks' paths with their crosstalk, what was borrowed before an open latch, overridden delays and transitions, and
  ideal nets. With CCS, a cell's current starts from a ramp with the path's transition.
- **No path gets worse by it.** Where a delay of its own would be worse, as in a table that falls while the transition grows, the path
  keeps the one it had.
- **The report** shows both: `Slack: 0.705 ns, with its own transitions; 0.652 with the worst at each pin`. With `-list` the second
  is in the column `Before`. Stored paths have it as `graph_slack`.
- **Everything else** goes by slack without it: `sta_summary`, `sta_failures`, a snapshot's summaries and violations, and the
  properties of pins. An endpoint can so be among the violations though its worst path passes when it is timed on its own.
- **The limit.** `worst` stops at an endpoint after `path_recalc_limit` paths (10000). `STA-SRC-034` then says at how many
  endpoints, and how bad a path there may still be.

```tcl
sta_paths -check setup -slack_below 0 -count 100 -path_recalc worst
```

### Timing exceptions and path groups

Each command makes a `StaException` with one `StaExceptionPoint` per point set
(`OBJECTS.md`). Every one takes `-from`/`-rise_from`/`-fall_from` and
`-to`/`-rise_to`/`-fall_to` (clocks, ports, pins, or cells meaning their pins; one of
each), and any number of `-through`/`-rise_through`/`-fall_through` (ports, pins,
cells, nets), kept in the order given. At least one point set is needed
(`STA-SDC-050`). An exception of the same kind, checks, transition and points
replaces an earlier one.

| Command | Options and STA's choices |
|---|---|
| `set_false_path` | `-setup`, `-hold`, `-rise`, `-fall`, `-comment` |
| `set_multicycle_path` | multiplier (an integer); `-setup`, `-hold`, `-start`, `-end`, `-rise`, `-fall`, `-comment` |
| `set_max_delay`, `set_min_delay` | delay; `-rise`, `-fall`, `-ignore_clock_latency`, `-comment`, `-probe` (2.2; recorded, not applied: `STA-SDC-045`). A max delay is a setup check, a min delay a hold check |
| `group_path` | `-name group` or `-default` (one, `STA-SDC-051`), `-weight` (default 1), `-comment`. The first `-name` makes the `StaPathGroup`; a later `-weight` changes it. Points put in another group move there. `auto_async`, `auto_clock_gating` and `auto_default` are STA's own names (`STA-SDC-059`) |

**Priority** (STA's rule; SDC has none): false path
over max/min delay over multicycle; group paths are separate. Within a kind the more
specific wins, scored from-pin 16, to-pin 8, through 4, from-clock 2, to-clock 1; then
the later command. Clocks that `set_clock_groups` keeps apart stay apart, whatever an
exception says.

**Which paths match.** `-from` names a launching clock or where paths start: a register's or latch's clock
pin, an input port, or a cell for its registers. A register's or latch's output pin is accepted too, and means the paths
its clock pin launches through that output; it is as specific as the clock pin. `-to` names a capturing clock or where they end:
a data pin with a check, an output port, or a cell. `-through` sets must be met in
order. `-rise_from` and the like mean the transition at that object, for a clock its edge;
plain `-rise` and `-fall` mean the data's transition at the endpoint. A hierarchical cell in
`-from` or `-to` means the cells in it, and a hierarchical pin in `-through` the paths that
cross the block's boundary there.

A `set_false_path`, `set_multicycle_path` or `group_path` object where no path starts or ends is
ignored, with a warning that says what to name instead (`STA-SRC-027`). In a `set_max_delay` or `set_min_delay` it
is an error (`STA-SRC-019`): elsewhere such a command cuts paths in two at that pin, which STA
doesn't do. A `set_max_delay` from a register's output is accepted, with the launching clock's latency
and the register's own delay counted: the slack is never better than if the path started at the output.
For `set_min_delay` the same would hide violations, so that is an error.

**What they do**
- **`set_multicycle_path N -setup`** moves the capture edge N - 1 periods of the capturing clock
  later; with `-start`, the launch edge that many launching periods earlier. The hold check
  follows it. **`N -hold`** moves the hold check back by N launching periods; with `-end`,
  capturing ones. Without `-setup` or `-hold` it means N for setup and 0 for hold.
- **`set_max_delay`** and **`set_min_delay`** take the place of the time between the clocks'
  edges. Setup and hold times, input and output delays, clock latency and uncertainty count as
  before. With `-ignore_clock_latency` neither clock's latency does.
- They need no clock at either end. An input without an input delay starts at 0, an output
  without an output delay has none to subtract (nor do the cases a delay with `-rise` or `-max`, say, leaves out), and a register no clock reaches still has its
  setup and hold times.

### Operating conditions, wire load, multi-voltage, power and area

Library object names are checked against the loaded libraries when any are loaded
(`STA-SDC-052`); they are kept as names, as libraries aren't saved.

| Command | Options and STA's choices |
|---|---|
| `set_operating_conditions` | a condition, or `-max`/`-min` conditions (`STA-SDC-053`); `-library`, `-max_library`, `-min_library`, `-object_list cells` (none: the design), `-analysis_type single\|bc_wc\|on_chip_variation` (recorded only: STA always analyses min and max). New conditions on the same objects replace the old |
| `set_wire_load_model` | `-name model` (required), `-library`, `-min`, `-max`, cells or ports (none or `[current_design]`: the design) |
| `set_wire_load_selection_group` | group name; `-library`, `-min`, `-max`, objects as above |
| `set_wire_load_mode` | `top`, `enclosed` or `segmented` |
| `set_wire_load_min_block_size` | area (library area units) |
| `set_voltage` | max-case voltage; `-min` voltage, `-object_list` supply nets by name (none: the design's). A voltage for the same supplies replaces the old |
| `create_voltage_area` | `-name` (required; the same name replaces it), `-coordinate {x1 y1 x2 y2 …}` (microns: a rectangle's corners or a polygon), `-guard_band_x`, `-guard_band_y`, cells |
| `set_level_shifter_strategy` | `-rule all\|low_to_high\|high_to_low` (default all) |
| `set_level_shifter_threshold` | `-voltage` and `-percent` (default 0). Both commands set the mode's one `StaLevelShifterRule` |
| `set_max_dynamic_power`, `set_max_leakage_power` | power, optional unit (`GW` … `aW`; none: the mode's power unit) |
| `set_max_area` | area (library area units) |
| `set_min_porosity` | dropped from SDC 2.2: accepted and ignored (`STA-SDC-054`) |

## Reports

### sta_write_report_tables

```
sta_write_report_tables [-help] [snapshot]
```

Makes Layout Engine's report tables of a snapshot (default: the newest), for its Reports panel and
`write_report_csv`, and returns them. It times nothing.

| Table | A row for each |
|---|---|
| `sta_summary` | `StaSummary`: a path group's slack; `fail` when an endpoint is violated |
| `sta_failures` | `StaViolation`: what fails, with its own unit, up to the snapshot's `max_violations` |
| `sta_paths` | `StaPath`: the stored paths; `fail` when the slack is negative |

The tables' source is `sta`. Each call replaces them, as one undo step. Another table with one of these names is
left alone, and is an error (`STA-RPT-009`). `write_db` doesn't save report tables.

```tcl
sta_run -count 100
sta_write_report_tables
write_report_csv -tables {report_table:sta_failures} reports
```

### sta_paths

```
sta_paths [-help]
    [-from list | -rise_from list | -fall_from list]
    [-through list | -rise_through list | -fall_through list]...
    [-to list | -rise_to list | -fall_to list]
    [-check {setup hold pulse_width period skew unconstrained}] [-in_group list] [-scenarios list]
    [-count n] [-per_endpoint n] [-distinct_routes] [-path_recalc off|listed|worst]
    [-slack_below time] [-slack_above time] [-split_by {group scenario}]
    [-with_clocks] [-with_master_clocks] [-split_nets] [-columns {slew load derate crosstalk sigma}]
    [-list] [-digits n] [-file name [-append]]
sta_paths -stored list [-with_clocks] ... [-list] [-digits n] [-file name [-append]]
```

Brings timing up to date and prints the worst paths and clock checks of the active scenarios. By
default that is the worst of every kind of timing check over all of them, so that none can be
missed. Returns nothing. Where `sta_run`
gives an error instead of slack, so does this.

**Which checks**

Each kind has a list of its own, worst first, in this order:

| `-check` | Kinds of check |
|---|---|
| `setup` | `setup` (output delays too), `recovery`, `clock gating setup`, `data setup` (`set_data_check` and libraries' non-sequential checks), `no-change setup` |
| `hold` | `hold`, `removal`, `clock gating hold`, `data hold`, `no-change hold` |
| `pulse_width` | `high pulse width`, `low pulse width` |
| `period` | `minimum period` |
| `skew` | `largest skew`, between two clock pins of a cell |
| `unconstrained` | `unconstrained`: nothing. Only with the option `time_unconstrained_data` |

Without `-check` it is all of them; `both` is `setup` and `hold`. A scenario that is off for setup or hold has
no such paths. `-slack_below 0 -count 100` gives what
fails, up to 100 of every kind.

`unconstrained` paths are those nothing checks where they end: at an output without an output delay, at a
register no clock gets to, or, from an input without an input delay, at any of these. What a false path or
`set_clock_groups` leaves unchecked isn't there: that was asked for. They have an arrival time instead of a slack, the latest first, and are
left out with `-slack_below`, `-slack_above` and `-in_group`.

`pulse_width`, `period` and `skew` are about a clock at a pin (`sta_clock_pulses` says how they are worked out and lists them
shortly). They have no path from or through anything, so with those options they are left out; `-to` can
name the pin, its cell or the clock, and their group is the clock's. A pin has one for each kind, for the clock
where it is worst.

**Which paths**

| Option | |
|---|---|
| `-from`, `-through`, `-to` | Only paths from, through and to these. `-through` can be repeated: the path passes one object of each, in that order. |
| `-rise_...`, `-fall_...` | The same, with that transition at the object. For a clock: launched (`-rise_from`) or captured (`-rise_to`) by that edge of it. |
| `-check` | What is checked (above). |
| `-in_group` | Only these path groups: the capturing clock's name, or `auto_async` for recovery and removal, `auto_clock_gating` for clock gating cells. |
| `-scenarios` | Only these active scenarios. |
| `-count` | The most paths in each list: one for each kind of check, and more with `-split_by`. Default: `-per_endpoint`. |
| `-per_endpoint` | The most paths to each endpoint in a list. Default 1. |
| `-distinct_routes` | Of paths over the same pins with other transitions, only the worst. |
| `-path_recalc` | Time paths again on their own: `off`, `listed` or `worst` ("Paths timed on their own"). By default what the option `path_recalc` says. |
| `-slack_below`, `-slack_above` | Only paths with slack below or above this. |

Objects are tokens (`[get_pins u1/Z]`, `sta_clock:func/CLK`) or full names. A name is looked
up as a clock (not in `-through`), a port or pin, a cell, a hierarchical cell, then a net
(only in `-through`). `-from` takes startpoints: a register's clock pin or the register
itself, an input port, or the launching clock. A register's or latch's output there means the paths
launched through it, as in the timing exceptions; they are still shown from the clock pin on.
`-to` takes endpoints: a data pin or its cell,
an output port, or the capturing clock. A hierarchical cell there means the cells in it. An
object that doesn't exist is an error (`STA-RPT-003`), not an empty report.

The paths of a kind are one list over all the active scenarios and path groups, ordered by slack, and each
says which scenario and group it is from. `-split_by` makes lists of their own. `-count` and
`-per_endpoint` count in each list:

| | `-count N` gives, for each kind of check |
|---|---|
| (neither) | the N worst paths of all |
| `-split_by group` | N per path group, over all scenarios; groups of the same name are one |
| `-split_by scenario` | N per scenario, over all its path groups |
| `-split_by {group scenario}` | N per path group in each scenario |

With `-split_by scenario`, a
scenario with no paths to show says so.

**What a path looks like**

```
Path 0
====================================================================
Start:    r1/CK
End:      r3/D
Clocks:   clk rise to clk rise
Check:    setup
Slack:    0.705 ns
Scenario: default
Group:    mine
Status:   pass
====================================================================

Data path
====================================================================
Cell    Wire    Fanout  Total   Properties            Reference  Pin
====================================================================
0.105   0.000   2       0.105   rise                  DFFR_X1    r1/CK -> Q
0.048   0.000   1       0.153   fall                  NAND2_X1   g1/A -> Z
0.063   0.000   1       0.216   rise                  AOI21_X1   g2/A1 -> Z
        0.000           0.216   rise                  DFFR_X1    r3/D
====================================================================

Start clock path
====================================================================
Cell    Wire    Fanout  Total   Properties            Reference  Pin
====================================================================
                1       0.050   rise, source latency             clk
0.050   0.000   3       0.100   rise, shared          CKBUF_X1   ckb/A -> Z
        0.000           0.100   rise                  DFFR_X1    r1/CK
====================================================================

End clock path
====================================================================
Cell    Wire    Fanout  Total   Properties            Reference  Pin
====================================================================
                1       0.030   rise, source latency             clk
0.050   0.000   3       0.080   rise, shared          CKBUF_X1   ckb/A -> Z
        0.000           0.080   rise                  DFFR_X1    r3/CK
====================================================================

Slack
====================================================================
   1.000   one period of clk
  -0.216   data path
  -0.020   clock skew: 0.080 at end, 0.100 at start
   0.020   credit for the shared clock path
  -0.020   clock uncertainty
  -0.059   setup time of end
   0.705   slack
====================================================================
```

This one is from `sta_paths -check setup -in_group mine -with_clocks`. Paths are numbered from 0 through the
whole report.

- **The first block** says what the path is. `Clocks` are the launching and the capturing clock's
  edges. `Status` is `pass` for a slack of zero or more. A failure too small for the digits
  shown says so.
- **Data path**: a row for each cell, from its input to its output pin, and one for the pin at the
  end. `Cell` is the cell's delay, and `Wire` that of the net before it. `Fanout` is how many pins
  the net after the cell goes to; an output port counts as its `set_port_fanout_number`, else 1.
  `Total` adds the delays up from zero at the start. A start at a port has a row too, with the port's drive
  (`set_drive`, `set_driving_cell`) under `Cell`. `Properties` has the transition at the row's
  last pin, and `Reference` the cell's name in its library.
- **Start clock path** and **End clock path**: the clocks' ways to the start and to the check, from
  their source latency on. A cell both go through is marked `shared`. An ideal clock has one row
  after its source, with its latency. An ideal master's latency has a row where the
  master's way ends.
- **Slack**: amounts that add up to it, each with the sign it counts with. Rounded, they can be one
  off in the last digit.

| Line of the slack | |
|---|---|
| the time between the edges | From the launching to the capturing one: `one period of clk`, `same edge of clk`, or both edges with their times. `maximum delay` and `minimum delay` are `set_max_delay`'s and `set_min_delay`'s |
| `data path` | Its total |
| `input delay`, `output delay` | `set_input_delay` at the start, `set_output_delay` at the end |
| `clock skew` | The clock's arrival at the end less the one at the start. For a port, the arrival its delay is relative to. Not there when a delay ignores clock latency |
| `credit for the shared clock path` | What the path gets back because both clocks go through the same pins: see "Clock reconvergence pessimism". Not there when that is nothing |
| `clock uncertainty` | `set_clock_uncertainty` and `set_clock_jitter`, when there is any |
| `setup time of end` | The library's check: also `hold`, `recovery`, `removal` and `clock gating setup` or `hold` |

| Option | |
|---|---|
| `-with_clocks` | The two clock tables. A clock with no way to a pin, as an input or output delay's, has none. |
| `-with_master_clocks` | The same, and a generated clock's way starts at its master's source, unless its source latency was set. |
| `-split_nets` | A row for each net, with its fanout, its name in the last column and `RC` where its delay is over parasitics; the cells' rows have no `Wire` or `Fanout`. A net without a row, as after an ideal clock's source, has its fanout on its driver's row. |
| `-columns` | More columns before `Fanout`: `slew`, the transition time between the thresholds of `transition_lower_pct` and `transition_upper_pct` at the row's last pin; `load`, what that pin drives, wire and pins; `derate`, the factor in the row's delay (`set_timing_derate`); `crosstalk`, the part of the row's `Wire` that is crosstalk, with its own derate, already in `Wire` and `Total`; `sigma`, the standard deviation of the row's delay ("Statistical timing"), 0 without statistical timing. |
| `-list` | One line per path instead: number, slack, check, path group, scenario (when there are several), start and end, with the transitions there. Not with the four options above. |
| `-digits` | 0 to 15; by default the option `report_digits`. |

Delays are shown with their derates in them. A net and a cell can have different ones, so
`-columns derate` splits the nets too, and it adds the check's derate to its line of the slack. A
net's factor there is the one for its delay without crosstalk.

`-file` writes the report to a file instead of printing it, and `-append` adds it to the end of
that file; when the command fails, the file is left as it was.

**Stored paths:** `-stored` prints what `sta_run` stored, instead of looking for paths. It takes a list
of snapshots, for all they have, and of `StaPath` and `StaClockCheck` objects. They are printed as they were then, kind by
kind and otherwise in the list's order, and timing isn't brought up to date. The report says
which update they are from, and when the design or its constraints changed since. It goes with the
layout options, not with those that choose paths, nor with `-split_by`. For a whole snapshot it also
says how many clock pins weren't checked.

**Units:** times and loads, `-slack_...` limits included, are in the units of the
mode's `set_units` where that chose other than ns and pF, else in the session's
(`set_user_units`). With several modes, the first scenario's decides. The report's second line names them.
`sta_run` uses the same units for each scenario's slack.

**A clock's pulse, period or skew** has the same blocks, without a data path:

```
Path 10
====================================================================
Start:    r2/CK
End:      r2/CK
Clocks:   clk rise to clk fall
Check:    high pulse width
Slack:    -0.019 ns
Scenario: default
Group:    clk
Status:   fail
====================================================================

Start clock path
====================================================================
Cell    Wire    Fanout  Total   Properties            Reference  Pin
====================================================================
                1       0.050   rise, source latency             clk
0.069   0.000   6       0.119   rise, shared          CKBUF_X1   c0/A -> Z
        0.000           0.119   rise                  AFF_X1     r2/CK
====================================================================

End clock path
====================================================================
Cell    Wire    Fanout  Total   Properties            Reference  Pin
====================================================================
                1       0.030   fall, source latency             clk
0.054   0.000   6       0.084   fall, shared          CKBUF_X1   c0/A -> Z
        0.000           0.084   fall                  AFF_X1     r2/CK
====================================================================

Slack
====================================================================
   0.360   clk rise to clk fall
  -0.035   clock latency: 0.084 at end, 0.119 at start
   0.026   credit for the shared clock path
  -0.020   clock jitter
  -0.350   minimum high pulse width, from the library
  -0.019   slack
====================================================================
```

`Start` and `End` are the pin or, for a skew, the two pins. `Clocks` are the clock's edges at its source, and
`Properties` has the transitions they become at the pins. With `-with_clocks` the start clock path is that of
the edge that starts the pulse, late, and the end one that of the edge that ends it, early; for a skew the first is
early and the second late. A period is the same everywhere, so it has no clock paths. The slack's lines are
the time between the edges at the source, `clock latency` (the arrival at the end less the one at the start),
the credit, `clock jitter`, and the minimum, or first the largest skew, with what set it.

**Several kinds** in one report have a table before the paths: each kind's worst slack, whether that passes,
and its path's number. `Not checked` counts the clock pins with a minimum or a largest skew that can't be
compared: see `sta_clock_pulses`.

Unconstrained paths aren't shown yet.

```tcl
sta_paths
sta_paths -slack_below 0 -count 20 -list
sta_paths -check hold -count 10 -slack_below 0
sta_paths -from [get_ports in*] -to u_core/r1 -with_clocks -split_nets -columns load
sta_paths -list -count 100 -file worst.rpt
sta_paths -list -count 10 -split_by {group scenario}
sta_paths -stored [get_sta_paths -filter {.check == HOLD}] -with_clocks
```

### sta_crosstalk_nets

```
sta_crosstalk_nets [-help] [-check setup|hold|both] [-scenarios list] [-count n] [-digits n] [-file name [-append]]
```

Brings timing up to date and prints the nets whose delay crosstalk changes most, the largest change
first: made slower for setup (the default), faster for hold. At most `-count` nets for each (default 10). Each net has one row, for the load,
transition and scenario where it changes most:

| Column | |
|---|---|
| `Delay`, `Slew` | What crosstalk adds to the net's delay, and to the transition time at the load; negative for hold. Without derates. |
| `Slack` | The load's worst slack, with crosstalk in it; `-` where nothing constrains it. It may keep some clock reconvergence pessimism. |
| `Edge` | The net's transition. |
| `Neighbours` | How many neighbours were counted, the small ones too. |
| `Net`, `Load` | |
| `Strongest neighbour` | The one with the highest noise; `(unknown)` for an estimate's, `(small ones)` where there are no others. |

Without crosstalk in any of the scenarios it is an error (`STA-RPT-006`). `-scenarios`, `-digits`, `-file`
and `-append` are as in `sta_paths`, and so are the units.

```tcl
sta_set_option crosstalk true
sta_crosstalk_nets
sta_crosstalk_nets -check both -count 50 -file crosstalk.rpt
```

### sta_glitches

```
sta_glitches [-help] [-types list] [-endpoints] [-scenarios list] [-count n] [-with_passing] [-neighbours] [-digits n] [-file name [-append]]
```

Brings timing up to date and works out the glitches: what the neighbours of a net do to its voltage
while the net itself doesn't switch. Each receiver's highest glitch is compared with what the
receiver bears; the report says how many fail for each type and lists them, worst first.

| Type | The net is | The glitch goes | The neighbours |
|---|---|---|---|
| `low_up` | low | up, towards the supply | rise |
| `high_down` | high | down, towards ground | fall |
| `high_up` | high | above the supply | rise |
| `low_down` | low | below ground | fall |

**The glitch.** The net's driver holds it through a resistance, from its CCS noise current, else its
steady-state resistance, else its transition tables. From those it is what a transistor has near its rail, and
more for a higher glitch, since the transistor saturates. The neighbours are chosen as for crosstalk
(`crosstalk_min_share`, `sta_crosstalk_ignore` objects), but smaller ones are quiet, and each swings by its own supply, with
its fastest transition. Their noise is added up as far as they may switch at the same time: their
switching windows count (unless `crosstalk_any_time` is on), and clocks that are never both there are not added
up.

**Only real couplings count**: capacitances between two nets of the design, as an extractor
writes them. What an estimate gives before routing, to neighbours nobody knows, counts for delays
(`crosstalk`) but not here, where it is capacitance to ground. The report says how many of the design's
nets have real ones (`Nets with coupling capacitances: 1234 of 5000`). When no net has, the command warns
(`STA-SI-003`), prints no report and writes no file.

**The limit** is from, in this order (`Limit from`):

- `library table`: the lowest of the receiver's `noise_immunity_...` tables, at the glitch's width
  and the loads the receiver drives.
- `library curve`: its `hyperbolic_noise_...`. A glitch narrower than the curve's `width_coefficient` does nothing (`none`).
- `glitch_min_height`: that option's share of the receiver's supply.

**Through gates.** A `low_up` or `high_down` glitch that is higher than its limit is followed through the gates behind the receiver, where
their library has CCS noise data (`ccsn_first_stage` and `ccsn_last_stage` with a `dc_current` in the timing arcs). Such
data say what comes out of a gate, for the glitch's own waveform and the load. At each receiver further on, the net's
own glitch is added, as if both were highest at once, and the sum is compared with that receiver's limit.

- Where every branch gets under a limit, the glitch **dies out**: it doesn't fail, and `sta_run` doesn't store it. The report
  says how many receivers have one, and `-with_passing` lists them.
- It fails when it gets, higher than the limit there, to a pin of a register, latch, clock gate or
  macro, or an output port. The column `Reaches` names the first one.
- It also fails when it gets to a gate whose library doesn't have the data, or a net between two voltages: `Reaches` is
  where it was lost, which may be the receiver itself. With no such libraries the report is as without following.
- With other libraries or parasitics for early analysis, it fails when it does in either analysis.
- Constants and disabled arcs stop a glitch. Glitches on two inputs of a gate at once aren't combined.
- The option `follow_glitches` turns it off: then every glitch over its receiver's limit fails.

Near the height where a gate begins to switch, no model is certain. Against SPICE, of 1021 glitches that a SKY130
gate passes on at 0.3 of its supply or more, 51 came out lower than that here, and 15 more came out higher.

| Column | |
|---|---|
| `Slack` | `Limit` minus `Height`: negative fails, unless the glitch dies out. |
| `Height` | Volts from the level the net is held at. |
| `Width` | How long it is above half its height. |
| `Neighbours` | How many were counted; `Strongest neighbour` adds the most. |
| `Reaches` | Where a followed glitch ends, or `dies out`. Only there when some glitch in the list got through a gate or died out. |

| Option | |
|---|---|
| `-types` | Only these types. |
| `-endpoints` | Only receivers that are data, asynchronous or clock pins of registers, where a glitch may be stored. |
| `-with_passing` | List receivers that bear their glitch too. |
| `-neighbours` | After the list, a table for each receiver in it: what each neighbour adds, the height of its noise alone, its coupling and its transition time. |

Each receiver has one row, for the type and the scenario where its slack is worst. At most `-count` rows
are shown (default 10; 0 gives only the summary). The report says how many nets it couldn't check
because nothing says how strongly their driver holds them. Ideal nets, nets whose wire a `set_load`
replaces and nets without coupling have no glitches; a constant net has only those of its level.

Every call works the glitches out anew, whatever the option `glitches` and a scenario's `noise` say. With
one of those on, `sta_run` stores the failing ones as objects for scripts to read. It
doesn't need crosstalk to be on; where that is on, the transitions and windows are those with crosstalk.
Voltages are in volts. `-scenarios`, `-digits`, `-file`, `-append` and the other units are as in `sta_paths`.

```tcl
sta_glitches
sta_glitches -endpoints -neighbours -count 50 -file glitches.rpt
```

### sta_limits

```
sta_limits [-help] [-kinds list] [-scenarios list] [-count n] [-with_passing] [-digits n] [-file name [-append]]
```

Brings timing up to date and checks each pin's transition time, and what each driver drives,
against their limits. It prints how many pins fail each kind of limit and lists them, worst first.

| Kind | Compared | Set by |
|---|---|---|
| `max_transition` | The slowest transition time at each pin and port | `set_max_transition`, Liberty `max_transition` |
| `max_capacitance` | The largest load of each driver, wire and pins | `set_max_capacitance`, Liberty `max_capacitance` |
| `min_capacitance` | Its smallest load | `set_min_capacitance`, Liberty `min_capacitance` |
| `max_fanout` | The fanout loads that each driver's net adds up to | `set_max_fanout`, Liberty `max_fanout` |

**Which limit counts:** the tightest of all that apply to the pin. `Limit from` says where it is
from:

- `library`: the pin's own in its cell. An output pin without one has its library's
  `default_max_transition`, `default_max_capacitance` or `default_max_fanout` (`library default`).
- `driving cell`: at a port with `set_driving_cell`, the limits of the cell's output pin, unless
  it was set with `-no_design_rule`, or a later `set_drive` or `set_input_transition` replaced it.
- `design`: set on the current design.
- `clock`: set on a clock. It applies in the clock's network (`-clock_path`), to data that the clock
  launches (`-data_path`), or to both with neither option.
- `cell`: set on a cell. It applies to the cell's outputs, and `set_max_transition` to its inputs too.
- `pin` or `port`: set on it. A load or fanout limit on a pin or port that a net goes to
  applies to the net's driver.

A hierarchical cell or pin gets no limit, and a message says so (`STA-SRC-011`): name the leaf cells or
pins. Two commands of the same kind on the same object don't add up: the later one counts, for the
transitions and paths (`-rise`, `-clock_path` and so on) that it names.

**Fanout:** a load pin counts as its Liberty `fanout_load`, else its library's `default_fanout_load`,
else 1. An output port counts as its `set_fanout_load`, else its `set_port_fanout_number`, else 1.

**Not checked:** ideal nets, the networks of ideal clocks (the summary says how many pins that
is), and the transitions and loads of pins with a constant value. Scenarios whose `drv` is off are
left out; when that is all of them it is an error (`STA-RPT-007`).

Each pin has one row for each kind, for the transition and the scenario where it is worst. At
most `-count` rows are shown for each kind (default 10; 0 gives only the summary).
`-with_passing` lists pins that meet their limit too. Transition times are measured between
the thresholds of `transition_lower_pct` and `transition_upper_pct`, and library limits are converted
to them. `-scenarios`, `-digits`, `-file`, `-append` and the units are as in `sta_paths`.

```tcl
sta_sdc_eval { set_max_transition 0.2 [current_design] }
sta_limits
sta_limits -kinds {max_transition max_capacitance} -count 50 -file limits.rpt
```

### sta_depth_derates

```
sta_depth_derates [-help] [-cells patterns] [-scenarios list] [-count n] [-digits n] [-file name [-append]]
```

With `aocv_enabled` on ("Derates by depth and distance"), brings timing up to date and prints each cell's derates and
what gives them, those whose early and late derates are furthest apart first. A cell in both a clock's way and data has a row for each.

| Column | Meaning |
|---|---|
| `Depth` | The fewest cells of any path through the cell |
| `Distance` | How far apart those paths' cells can be, in microns |
| `Early rise` to `Late fall` | The derates of its delays, by the transition at its output, with guardbands and increments |
| `Part` | `clock` or `data` |
| `Derates from` | `corner` (a `StaDepthDerate`), `library` (its `ocv_derate` group) or `plain` (`set_timing_derate`, or none), before guardbands and increments |

`-cells` picks cells by name, as Tcl globs. At most `-count` rows (default 10) are shown for each scenario. Cells that no
path goes through aren't listed. With the option off it is an error (`STA-RPT-010`). `-scenarios`, `-digits`, `-file` and `-append` are as in `sta_paths`.

```tcl
sta_depth_derates -cells {u_core/*} -count 50 -file depth.rpt
```

### sta_clock_pulses

```
sta_clock_pulses [-help] [-kinds list] [-scenarios list] [-count n] [-with_passing] [-digits n] [-file name [-append]]
```

Brings timing up to date and checks how long the clocks stay high and low where they arrive, and how
often they come, against the minimum there, and how far apart two clock pins of a cell switch, against the
library's maximum. It prints how many pins fail and lists them, worst
first.

| Kind | Compared | Minimum set by |
|---|---|---|
| `high` | From a rising edge to the falling one after it | `set_min_pulse_width`, Liberty `min_pulse_width_high`, `min_pulse_width` timing groups (`rise_constraint`) |
| `low` | From a falling edge to the rising one after it | `set_min_pulse_width`, Liberty `min_pulse_width_low`, `min_pulse_width` timing groups (`fall_constraint`) |
| `period` | From an edge to the next one like it | Liberty `min_period`, `minimum_period` timing groups (the larger constraint) |
| `skew` | From an edge at another pin of the cell (`From pin`) to the same clock's edge here | A maximum: Liberty `skew_rising` and `skew_falling` timing groups |

**Which minimum counts:** the longest of all that apply. `Minimum from` says where it is from:

- `library`: the pin's own, in the corner's early or late library.
- `design` and `clock`: `set_min_pulse_width` without objects or on the clock. They are for the clock pins
  of registers, latches and clock gates.
- `cell`: on the cell, for its clock pins.
- `pin`: on that very pin, a clock pin or not.

On the same object the later command counts, for `-high`, `-low` or both as it says.
A hierarchical cell or pin gets no minimum, and a message says so (`STA-SRC-011`).

**The width** (`Actual`) is `Ideal` plus `Ends` less `Starts`, plus `Credit`, less `Jitter`, and with statistical timing less `Variation`:

- `Ideal`: the time between the two edges at the clock's source, the shortest where its waveform has
  several pulses. 0 where a pulse generator (`set_sense -pulse`) makes both from one edge.
- `Starts`: the late arrival, after its own edge, of the edge that starts the pulse. `Ends`: the early
  arrival of the one that ends it. Both include latencies and derates.
- `Credit`: with `shared_clock_credit`, the part of that difference between late and early that can't be real, since both
  edges take the same way: the smaller of the two edges' own differences, whatever `shared_clock_credit_edges` is.
- `Jitter`: `set_clock_jitter -duty_cycle`. For a period, and between two pulses of a generator, `-cycle`.
- `Variation`: `statistical_sigmas` standard deviations of the two arrivals together ("Statistical timing").

`set_clock_uncertainty` doesn't count: it is between two registers. A period is that of the clock,
the same at every pin, less its jitter.

**A skew** is `Ideal` plus `Ends` less `Starts`, less `Credit`, plus `Jitter` and `Variation`. `Ideal` is 0 where one clock
edge gets to both pins, else the time from its edge there to the next one here, the longest where its waveform has
several pulses. `Starts` is the early
arrival at the other pin and `Ends` the late one here. `Credit` is what `shared_clock_credit_edges` gives back, and `Variation`
leaves out what the clock cells both ways share vary by. Pins
that share no clock aren't checked.

**Not checked:** pins with a minimum that no clock gets to, such as an asynchronous reset driven by
data, and a pulse generator's output in an ideal clock's network, where its width isn't known. The report says how
many pins that is. Pins with a constant value aren't checked either.

Each pin has one row for each kind, for the clock and the scenario where it is worst. At most
`-count` rows are shown for each kind (default 10; 0 gives only the summary). `-with_passing` lists
pins that meet their minimum too. `-scenarios`, `-digits`, `-file`, `-append` and the units are as in
`sta_paths`.

```tcl
sta_sdc_eval { set_min_pulse_width -high 0.2 [get_clocks clk] }
sta_clock_pulses
sta_clock_pulses -kinds {high low} -with_passing -count 50 -file pulses.rpt
```

`sta_paths` reports the worst of these checks too, with the amounts and, with `-with_clocks`, the clock
paths behind each.

### sta_audit

```
sta_audit [-help] [-only list | -skip list] [-scenarios list] [-count n] [-file name [-append]]
```

Looks for what keeps STA from timing the whole design, or makes its times less exact. It prints how many
of each kind there are and lists the first `-count` (default 10; 0 gives only the summary).
`-only` and `-skip` choose the kinds:

| Kind | |
|---|---|
| `clock_missing` | Clock pins of registers, latches and clock-gating cells that no clock gets to |
| `several_clocks` | Such pins with several clocks that `set_clock_groups` doesn't keep apart |
| `clock_ideal` | Clocks with an ideal network at some registers: no `set_propagated_clock` |
| `clocks_unexpanded` | Pairs of clocks that data goes between, with no common period within the option `clock_lcm_limit`, unless `set_clock_groups` keeps them apart. A false path between them doesn't count as that |
| `generated_clock_broken` | Generated clocks without edges, or whose master doesn't get to their `-source` pin |
| `input_without_delay` | Input ports that lead somewhere and have no `set_input_delay`. Not a clock's source |
| `output_without_delay` | Output ports that something drives and that have no `set_output_delay` |
| `delay_incomplete` | Input and output delays without a clock, or without a case that the scenario's analyses need, such as `-min` for hold |
| `endpoint_unchecked` | Data pins of registers, and outputs with a delay, where no path is checked, with the reason |
| `latches_in_series` | Latches that get data from another latch that the same clock edge opens, so data can run through both |
| `loop` | Combinational loops, and where each was cut |
| `black_box` | Cells that no library, or none of the corner's, has |
| `net_without_rc` | Nets without parasitics in the scenario's corner. Not ideal nets |
| `cell_without_currents` | Where some library has output currents (CCS): cells with an arc that is timed by its delay tables, because the library has no output currents for it that can be used |
| `cell_without_variation` | In statistical timing: cells with a delay, or a setup, hold, recovery or removal time, that neither a library (LVF) nor a `StaCellVariation` says the variation of, so it counts as exact |
| `level_shifter_missing` | Pins on a supply with another voltage than their driver's, where no level shifter is between. How much is allowed, and which way, is what `set_level_shifter_threshold` and `set_level_shifter_strategy` say: a difference has to be above both `-voltage` and `-percent` (of the driver's voltage), and above 1 mV |
| `level_shifter_wrong` | Level shifters that are made for the other direction (`level_shifter_type`), outside their library's `input_voltage_range` or `output_voltage_range`, or whose input is on a supply with another voltage than its driver's |
| `isolation_missing` | Pins that are on in a power state where what drives them is off, and that aren't the data pin of an isolation cell or of a level shifter with an enable. A level shifter without one passes on whether its own driver is off |
| `always_on_switched` | Always-on cells, and cells with a backup supply, whose supply that has to stay on comes from a power switch. Not isolation cells |
| `supply_mismatch` | Power pins that the netlist connects to another supply than the power intent, with both supplies and which one the pin has in timing. That is the power intent's where a connection (`connect_supply_net`, `connect_supply_set`) names it. Where only the primary supply of the cell's domain says otherwise it is the netlist's, and the difference may be meant |
| `other_voltage` | Cells that a voltage exception (`create_sta_voltage_exception`) gives a library for another voltage than their supply's, with both voltages. Not looked for where the scenario's cells can't have their libraries (`STA-UPF-021`) |

`supply_mismatch` leaves out pins that often have another supply than their domain, unless a connection names them: backup pins, those of isolation cells, level
shifters and power switches, and those of always-on cells without a backup pin. A netlist net that the power intent doesn't have isn't compared (`STA-UPF-005`).

The last six need power intent (`read_upf`), and `other_voltage` and those about level shifters also the supplies' voltages (`sta_voltages` shows both).
Where a supply or its voltage isn't known, nothing is found. `isolation_missing` looks at every power state of the design, not only the mode's.
States that say whether both supplies are on or off decide, such as a row of a power state table; where there are none, any state that says the driver's
supply is off does. What UPF strategies ask for (`set_isolation`, `set_level_shifter`) isn't compared with the design's cells.

Constant pins, and arcs that `set_disable_timing` or a constant switches off, are left out, but not by these six. Each thing is listed
once for all scenarios; `Scenarios` says which have it when not all do.

When a scenario can't be timed, the report says why and still looks for what doesn't need
timing. A kind that couldn't be looked for has `-` for its count.

`-scenarios`, `-file` and `-append` are as in `sta_paths`.

```tcl
sta_audit
sta_audit -skip {clock_ideal net_without_rc}
sta_audit -only endpoint_unchecked -count 1000 -file unchecked.rpt
```

### sta_coverage

```
sta_coverage [-help] [-kinds list] [-reasons list] [-scenarios list] [-count n] [-file name [-append]]
```

Prints how many of the design's timing checks at least one scenario times, and why the others are never timed.
A check that any of the scenarios times counts as timed, met or not.

A check is a constraint that a library has for a pin, the check of a clock gate, or that of an output port. Rising and
falling data, and a library's conditions (`when`), are one check. They are counted by kind:

| Kind | |
|---|---|
| `setup`, `hold`, `recovery`, `removal` | Those of registers, latches and memories |
| `gate_setup`, `gate_hold` | The enable of a clock gate, integrated or made of plain cells |
| `data_setup`, `data_hold` | One data pin against another: a library's, or `set_data_check` |
| `nochange_setup`, `nochange_hold` | Data that must not change while a clock is active |
| `output_setup`, `output_hold` | Output ports |
| `pulse_high`, `pulse_low`, `period`, `skew` | The pulse widths, periods and skews of `sta_clock_pulses`. A library's width for a pin that isn't a clock pin, such as a reset, counts only where a clock gets to it: a pulse of data isn't timed |

With power intent (`read_upf`), a second table has the same counts by power domain, with how many checks are always off, and a third
the power states that none of the scenarios' modes is in.

Each check that is never timed has one of these reasons, the first that is found going back from the check. Where there
are several ways to a pin, what is missing on one goes before what is switched off on another:

| Reason | |
|---|---|
| `off` | A supply is off in the mode's power state |
| `disabled` | `set_disable_timing` |
| `constant` | A pin is constant: `set_case_analysis`, `set_logic`, a tie cell, or isolation in the power state |
| `condition` | Constants at the cell's other pins leave nothing to pass |
| `false_path` | Every path to it is false: `set_false_path` |
| `clocks_apart` | Only between clocks that `set_clock_groups` keeps apart |
| `stopped` | `set_sense -stop_propagation` |
| `no_clock` | No clock gets to the check's clock pin, or to where its data starts |
| `no_delay` | A port has no `set_input_delay` or `set_output_delay`, or not the `-min` or `-max` that this check needs |
| `delay_without_clock` | The port's delay has no clock |
| `not_connected` | Nothing drives a pin |
| `black_box` | Data comes from a cell that no library has, or that has no timing |
| `loop` | A combinational loop is cut on the way |
| `preset_clear` | Data comes only through preset and clear, which needs the option `async_pin_to_output_paths` |
| `no_library_time` | The corner's libraries don't have the check, or a delay on the way |
| `gate_unclear` | A plain cell gates the clock, but nothing says at which level it is open. `set_clock_gating_check -high` or `-low` says it |
| `pulse_unknown` | The clocks there make no known pulse, or share none with the other pin of a skew |
| `analysis_off` | No scenario does this analysis (`setup`, `hold` or `drv` of the scenario) |
| `other` | Something else |
| `differs` | The scenarios have different reasons. The list says each one's |

Where the scenarios have the same reason from different commands, the list has all of them, with `;` between.

`Causes` then lists what is behind the most checks, with the file and line of its command, and after that each reason has a list of its checks.
`Set at`, the last column as file names can be long, is the line of the SDC or UPF command. For a command in a proc it also has the line that called the proc, `procs.sdc:4 (from top.sdc:12)`,
and an object that several UPF commands made has the lines of all of them. `-` is for what no file set: a command typed at the prompt, or something that is missing.

- `-kinds` counts only these kinds of checks.
- `-reasons` lists only checks with these reasons. It doesn't change the counts.
- `-count` is the most causes, power states and checks per reason to list (default 10; 0 gives only the summary).
- `-scenarios`, `-file` and `-append` are as in `sta_paths`. A scenario that can't be timed is named and not counted.

```tcl
sta_coverage
sta_coverage -kinds {setup hold} -count 0
sta_coverage -reasons {false_path constant} -count 1000 -file untimed.rpt
```

### sta_failures

```
sta_failures [-help] [-scenarios list] [-count n] [-digits n] [-file name [-append]]
```

Brings timing up to date and prints everything that fails in the active scenarios: how many endpoints
or pins fail each kind of check, then the worst of each kind.

- The kinds are those of `sta_paths`, `sta_limits`, `sta_clock_pulses` and, where glitches are worked
  out, `sta_glitches`, with the same numbers.
- An endpoint or pin counts once for each kind, with its worst slack and the scenario that has it. One that fails
  both setup and recovery counts for both.
- Kinds that nothing in the design is checked for, and analyses that are off, are named below the summary.

At most `-count` are listed for each kind (default 10; 0 gives only the summary).

```tcl
sta_failures
sta_failures -count 100 -file failures.rpt
```

### sta_summary

```
sta_summary [-help] [-scenarios list] [-digits n] [-file name [-append]]
```

Brings timing up to date and prints, for each active scenario, the worst setup and hold slack, the sum of
the negative ones and how many endpoints fail, and how many pins fail a check of the clocks' pulses, an
electrical limit or a glitch (`-` where nothing was checked); then the slacks of each path group. The
slack of an endpoint in several groups counts in each, and once in the scenario's line.

### sta_clocks

```
sta_clocks [-help] [-clocks list] [-scenarios list] [-digits n] [-file name [-append]]
```

Prints each mode's clocks. Works no delays out.

- `Edges`: the times of the edges in one period, the first rising.
- `Delays`: `computed` where the clock's network is propagated, `ideal` where it isn't, and `computed to n`
  where it is for n of the clock's pins.
- `Pins`: the clock pins of registers, latches and clock gates that the clock gets to.
- For generated clocks, a second table says how each is made, from which master, and through which pin the master comes.

### sta_clock_skew

```
sta_clock_skew [-help] [-clocks list] [-count n] [-scenarios list] [-digits n] [-file name [-append]]
```

Brings delays up to date and prints, for each clock edge, the earliest and the latest time it gets to a pin
where it does something, and the time between the two: `Skew`. A pin counts where an edge starts data, or where
data is checked against it, so a register on the falling edge doesn't count for the rising one. Times are
counted from that edge at the clock's source, latency included. The earliest is worked out with the
early delays and the latest with the late ones, without the credit for what both paths share: `sta_shared_clock`
gives that for two registers.

Then come the `-count` pins it gets to last and first (default 3; 0 gives only the summary), with the number
of cells on the late path from the clock's source.

### sta_shared_clock

```
sta_shared_clock [-help] -from register -to register [-check setup|hold|both] [-scenarios list] [-digits n] [-file name [-append]]
```

Prints the pins that the clock paths to two registers have in common, from the source on, and the credit that a
path from the one to the other gets for them. Name a register, a latch or an integrated clock-gating cell, or its clock pin.

- `Late` and `Early`: when the edge gets to the pin with late and with early delays. `Difference` between them can't be real for
  both registers at once.
- `Credit`: what `shared_clock_credit` gives back in the slack of such a path. It is the difference at the last shared
  pin, less what crosstalk or source latency may make different between the launching and the capturing edge.
- `Edge`: the transition there; `both` where the two edges differ and `shared_clock_credit_edges` is `either`.

There is a table for each pair of clock edges, for setup and for hold.

```tcl
sta_shared_clock -from r1 -to r2 -check setup
```

### sta_net

```
sta_net [-help] nets [-scenarios list] [-digits n] [-file name [-append]]
```

Brings delays up to date and prints, for each net, named itself or by a pin on it:

- its capacitance and resistance, late and early, and where its RC is from;
- its drivers, with their transition times;
- its loads, with the wire delay from the driver, the transition time, and the pin's capacitance.

Coupling capacitance is shown as extracted; how it counts is in "Crosstalk". Transition
times are measured as in the other reports.

### sta_exceptions

```
sta_exceptions [-help] [-unused] [-count n] [-scenarios list] [-digits n] [-file name [-append]]
```

Prints each mode's false paths, multicycle paths, maximum and minimum delays and path groups, in the order they were set.

- `Ends`: how many endpoints a checked path that it matches gets to. 0: it matches nothing.
- `Decided`: those where it decides, for one of those paths, because no other exception wins over it.
- `-unused`: only those with `Decided` 0, which could be removed without changing any timing.

Below the table come objects that no path starts or ends at (`STA-SRC-011`), and exceptions with objects that are
no longer in the design. At most `-count` are listed (default 10). Setup and hold are both looked at, whatever
the scenario has on, in the mode's first active scenario. The mode's arrivals are worked out once more for this, with false paths
left in.

```tcl
sta_exceptions -unused -count 100
```

### sta_constants

```
sta_constants [-help] [-count n] [-scenarios list] [-file name [-append]]
```

Prints the pins that don't switch in each mode, or switch one way only: those `set_case_analysis` and `set_logic_*` name, tie cells,
the enables of isolation cells that isolate in the mode's [power state](#power-states), and the pins that get their value from those, with the ones it comes from. At most `-count` are listed of each (default 10; 0 gives only
the summary).

### sta_cut_arcs

```
sta_cut_arcs [-help] [-reasons list] [-count n] [-scenarios list] [-file name [-append]]
```

Prints the cell arcs, net arcs and checks that each mode doesn't time, and why:

| Reason | |
|---|---|
| `disabled` | `set_disable_timing`, with the object it was set on |
| `off` | A pin's supply is off in the mode's power state. Not listed for a mode without one |
| `constant` | One of the arc's pins is constant |
| `condition` | Constants at other pins of the cell, or a pin that switches one way only, leave nothing to pass |
| `loop` | A combinational loop is cut there |
| `preset_clear` | Preset and clear arcs, without the option `async_pin_to_output_paths` |

Each arc has one reason: `disabled` where that holds too, else `off`, else `preset_clear`, else the first of the others. An arc that passes only some of its transitions isn't there.

### sta_units

```
sta_units [-help] [-scenarios list] [-file name [-append]]
```

Prints what unit each quantity has in the reports, and in each mode's SDC commands.

### sta_explain_delay

```
sta_explain_delay [-help] -from pin -to pin [-scenario scenario] [-min]
```

Prints how the delay and transition of each arc between two pins were worked out,
updating delays first if anything changed.

- `-from`, `-to`: a cell's input and output pin, or a net's driver and one of its
  loads. Pin or port tokens (`pin:u1/A`, `port:in`), or full names (`u1/A`).
- `-scenario`: the scenario (default: the current one, else the first active one).
- `-min`: min (early) delays instead of max.

For a cell's arc it shows, per transition, the net's load as a pi model, the
effective capacitances and the passes they took, each table lookup with the axis points
around it, and the driver's resistance. For a cell timed by its library's output currents it shows the
capacitances they come to and what receivers add, instead of the tables. For a net's arc it shows the load's Elmore delay,
and the poles its wire response was fitted with; with crosstalk also the driver's
resistance, each neighbour's coupling, the height of its noise and when it does most, and what they add to
the delay and the transition. Values have three more digits than
`report_digits`. Unknown pins and pins no arc joins are errors
(`STA-DLY-008`).

```
sta_explain_delay -from u1/A -to u1/Z
sta_explain_delay -from u1/Z -to u2/A -min
```

## Options

### sta_set_option

```
sta_set_option [-help] option value
```

Sets one analysis option, a field of the one `StaAnalysis` object
(`sta_analysis:sta`). The first call makes that object; until then every option
has its default and the design holds no STA object. Options are saved with the
design by `write_db`, and `undo` reverts a change (the first one deletes the
object, putting every option back to its default). Returns nothing.

Read options with `report_properties sta_analysis:sta` or
`get_properties sta_analysis:sta .<option>`. `update_sta_analysis` changes them
too, with the same checks; `delete_sta_analysis` restores every default.

Values: `true`/`false` (or `1`/`0`, `yes`/`no`, `on`/`off`) for a switch; an
integer or number in the range given; a choice in lower case (any case is
accepted); a time in the user units (`report_units`). An unknown option is
error `STA-API-004`, a bad value `STA-API-005`.

| Option | Default | Values | Meaning |
|---|---|---|---|
| `link_allow_black_boxes` | `false` | switch | Link placeholder instances (no design) as black boxes instead of failing (`sta_bind -allow_black_boxes`) |
| `delay_calc_model` | `auto` | `auto`, `nldm`, `ccs` | Cell delay model: `auto` takes a library's output currents where it has them (CCS) and else its delay tables, `nldm` the tables for every cell, and `ccs` is `auto` with a warning for cells without currents ("Cells as current sources") |
| `wire_delay_model` | `two_pole` | `two_pole`, `elmore` | Wire delay model: two poles (and a zero) fitted to each load's moments, or one pole at its Elmore delay |
| `table_extrapolation_warn` | `0.25` | ≥ 0 | Warn when a table lookup goes beyond its axis by more than this fraction of the axis range |
| `coupling_cap_factor` | `1.0` | ≥ 0 | Multiplies coupling capacitance grounded for delay calculation when crosstalk analysis is off, also where the neighbour isn't known, as before routing |
| `ignore_tristate_enables` | `false` | switch | Ignore three-state enable and disable arcs |
| `async_pin_to_output_paths` | `false` | switch | Time data through registers' preset and clear arcs, and count them in slews ("Where data goes") |
| `transition_lower_pct`, `transition_upper_pct` | `10`, `90` | 0 to below 100, lower below upper | The thresholds (% of the swing) that transitions you give and transitions STA reports are measured between: SDC's `set_input_transition`, `set_ideal_transition`, `set_clock_transition`, `set_driving_cell -input_transition_*`, `set_max_transition`; a library's own tables keep their own thresholds |
| `liberty_k_factor_scaling` | `false` | switch | Scale library values by their k-factors when a corner's conditions differ from the library's |
| `clock_lcm_limit` | `1000` | ≥ 1 | Most edges expanded to find a common period of two clocks |
| `latch_max_iterations` | `10` | ≥ 1 | Most passes of time borrowing through latch loops |
| `time_unconstrained_data` | `false` | switch | Time data that no clock or input delay constrains |
| `shared_clock_credit` | `true` | switch | Give back what timing a shared clock path both late and early costs ("Clock reconvergence pessimism") |
| `shared_clock_credit_edges` | `same` | `same`, `either` | Which transitions at the last shared pin get the credit |
| `shared_clock_credit_below` | `0` | time | Work the credit out exactly for endpoints with slack below this |
| `aocv_enabled` | `false` | switch | Derate by the depth and distance of paths ("Derates by depth and distance"); not together with `statistical_timing on` |
| `aocv_default_distance` | `0` | ≥ 0 (microns) | The distance of a path none of whose cells is placed |
| `statistical_timing` | `auto` | `auto`, `off`, `on` | Statistical timing: cells' delays vary ("Statistical timing"). `auto`: in corners whose libraries have LVF tables of cells' delays, or that have a `StaCellVariation`, unless `aocv_enabled` is on. `true` and `false` mean `on` and `off` |
| `statistical_sigmas` | `3.0` | > 0 | Standard deviations statistical slack is taken at |
| `statistical_transitions` | `true` | switch | In statistical timing a transition varies in step with its delay, and slows or speeds the next stage |
| `lvf_moments` | `true` | switch | In statistical timing, use the libraries' mean shift, standard deviation and skewness tables (LVF); `false` uses `ocv_sigma` tables only |
| `path_recalc` | `off` | `off`, `listed`, `worst` | Time paths again on their own, with their own transitions and crosstalk ("Paths timed on their own") |
| `path_recalc_limit` | `10000` | ≥ 1 | The most paths timed again at one endpoint with `path_recalc worst` |
| `crosstalk` | `false` | switch | Crosstalk delta delay and slew in every scenario ("Crosstalk") |
| `crosstalk_passes` | `2` | ≥ 1 | Most passes of timing windows and crosstalk deltas |
| `crosstalk_min_share` | `0.03` | 0 to 1 | A neighbour whose coupling is less than this fraction of the net's total capacitance is a small one ("Crosstalk") |
| `crosstalk_small_chance` | `0.1` | 0 to 1 | How likely each small neighbour is taken to switch with the net, for how many of them count together; 0: they are quiet |
| `crosstalk_any_time` | `false` | switch | Treat every neighbour as switching at any time |
| `glitches` | `false` | switch | Glitch analysis in `sta_run`, in every scenario; a scenario's `noise` turns it on for that one. `sta_glitches` doesn't need it |
| `glitch_min_height` | `0.3` | above 0, up to 1 | Glitch height, as a fraction of the supply, reported when a receiver has no noise immunity data |
| `follow_glitches` | `true` | switch | Follow glitches through gates whose library has CCS noise data: one that dies out before a register or port doesn't fail |
| `voltage_scaling` | `exact` | `exact`, `interpolate` | Timing at voltages no library was characterized at (`interpolate` needs voltage models) |
| `inc_full_threshold` | `0.3` | 0 to 1 | Re-time everything when more than this fraction of the graph changed |
| `report_digits` | `3` | 0 to 15 | Digits after the decimal point in reports |
| `result_retention` | `1` | ≥ 0 | How many snapshots are kept, apart from those marked keep |
| `keep_paths_per_group` | `10` | ≥ 1 | Paths `sta_run` keeps per path group |
| `keep_paths_per_endpoint` | `1` | ≥ 1 | Paths `sta_run` keeps per endpoint |
| `keep_checks` | `both` | `both`, `setup`, `hold` | Checks `sta_run` stores paths for |
| `max_violations` | `10000` | ≥ 0 | Most violations `sta_run` keeps for each scenario and kind |

## Messages

Every diagnostic has an id `STA-<AREA>-<nnn>` (see `MESSAGES.md`). Each id is
printed at most its limit times (100 by default); further ones are only counted.
Those given so far are also objects: `get_sta_messages` (`StaMessage`, `OBJECTS.md`).

### sta_mute

```
sta_mute [-help] ids
```

Stops printing the messages with these ids. They are still counted. Every id is
checked before any is suppressed.

### sta_unmute

```
sta_unmute [-help] ids
```

Prints the messages with these ids again.

### sta_set_message_limit

```
sta_set_message_limit [-help] [-id id] limit
```

Sets how many times a message is printed before further ones are only counted:
for one id with `-id`, otherwise for every id that has no limit of its own.
`0` prints none.

### sta_message_counts

```
sta_message_counts [-help]
```

Prints each message id that has occurred, with its severity, how many times it
occurred and was printed, and its first text (marked `(suppressed)` if it is).
