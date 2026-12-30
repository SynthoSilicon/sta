# sta database objects

Every STA object is a Layout Engine database object (plan §3.5), so Layout
Engine's generated commands work on it: `get_sta_<type>s` (name patterns, `-of`,
`-filter`), `get_properties` (with chained paths such as `.steps.pin`),
`report_properties`, and, where a class allows them, `create_sta_<type>`,
`update_sta_<type>` and `delete_sta_<type>`. Each pull request that adds or
changes a class or field updates its entry here.

Times, capacitances and other physical values read and filter in the session's
user units (`report_units`, `set_user_units`); they are stored in SI.

## What is saved

| Kind | Saved by `write_db` | Undo | Classes |
|---|---|---|---|
| Inputs | yes | yes | `StaAnalysis`, `StaMode` and the constraint classes, `StaCorner`, `StaSupplyVoltage`, `StaVoltageException`, `StaCellVariation`, `StaDepthDerate`, `StaScenario`, `StaCrosstalkIgnore`, `StaDelayOverride`, `StaTransitionOverride`, `StaCheckOverride`, `StaSpiceSetup` and its children, `StaVoltageModel` |
| Results | no: made by `sta_run` | no | `StaSnapshot`, `StaSummary`, `StaPath`, `StaClockCheck`, `StaPathStep`, `StaDelayCalculation`, `StaDelayNeighbour`, `StaGlitch`, `StaNeighbour`, `StaViolation` |
| Messages | no: counted anew in each session | no | `StaMessage` |
| SPICE results | no: `sta_read_spice_correlation` makes them again | no | `StaCorrelationRun`, `StaCorrelationResult` |

Liberty libraries are the liberty extension's objects (`LibertyLibrary`,
`LibertyCell` and the rest,
[its `OBJECTS.md`](https://github.com/SynthoSilicon/liberty/blob/main/docs/OBJECTS.md)):
session-only, read again with `liberty_read`. STA's saved classes name them
(a corner's `library_names`, a constraint's `lib_cells`) rather than reference them.

STA makes no object until you do, so a design saved without setting anything up
for timing holds no STA object and opens in a build without STA.

## Options

### StaAnalysis

The analysis options: one object, `sta_analysis:sta`, made by the first
`sta_set_option`. Until then every option has its default. Saved, undoable.

| Commands | |
|---|---|
| `sta_set_option option value` | Sets one option, making the object first if needed |
| `get_sta_analyses` | `sta_analysis:sta`, or nothing before the first `sta_set_option` |
| `update_sta_analysis sta_analysis:sta -<option> value` | Sets options, with the same checks (`STA-API-005`) |
| `delete_sta_analysis sta_analysis:sta` | Puts every option back to its default |
| `report_properties sta_analysis:sta` | Lists every option |

There is no `create_sta_analysis`.

| Field | Type | |
|---|---|---|
| `name` | string | Always `sta` |
| `top` | Design | The design being timed (`sta_bind -top`); empty means the current Layout's design, else the current Schematic's |
| every option | | One field per option in `COMMANDS.md` (`sta_set_option`), with the same name, default and range. Choices read in upper case (`NLDM`, `EITHER`); `sta_set_option` takes any case. `shared_clock_credit_below` is a time. |

## Corners and scenarios

Saved, undoable, made and changed with the generated `create_`, `update_`,
`delete_` and `get_` commands (`COMMANDS.md`, Scenarios). With none defined, timing
makes the `default` corner and scenario.

### StaCorner

| Field | Type | |
|---|---|---|
| `name` | string | Its name (`sta_corner:NAME`) |
| `library_names` | string list | Its libraries by name, in link order; empty: every loaded library, in load order. Libraries aren't saved, so they're matched by name when bound (`STA-SCN-004` for one not loaded) |
| `early_library_names`, `late_library_names` | string list | Libraries for early (min) and late (max) analysis when they differ; empty: `library_names` |
| `process` | double | Process factor; default 1 |
| `voltage` | voltage | Nominal voltage; unset (`{}`, the default): the libraries' own. `update_sta_corner -voltage {}` unsets it |
| `temperature` | double | Celsius; default 25 |
| `rc_corner` | string | The core `RcCorner` it reads parasitics from, by name (STA-041), for early and late analysis. Unset, with no `rc_corner_early` either: the only one; with several, timing fails (`STA-SCN-010`) |
| `rc_corner_early`, `rc_corner_late` | string | One for each instead, when they differ; late unset: the early one. Not with `rc_corner` (`STA-SCN-011`) |
| `supply_voltages` | StaSupplyVoltage list | Its per-supply voltages |
| `voltage_exceptions` | StaVoltageException list | Cells that may have a library for another voltage than their supplies' |
| `cell_variations` | StaCellVariation list | How much cells' delays vary, where their libraries don't say |
| `depth_derates` | StaDepthDerate list | Derates by the depth and distance of a path, instead of the libraries' |

A corner's process, voltage and supply voltages can't be negative (`STA-SCN-002`); one
a scenario uses can't be deleted (`STA-SCN-003`).

### StaSupplyVoltage

A corner's voltage for one supply net: `name` (the supply net, unique in the corner:
`sta_supply_voltage:CORNER/NAME`) and `voltage`.

### StaVoltageException

Cells that a corner times with the library nearest to their supplies' voltages where it has none for them, instead of
the error `STA-UPF-021` (`COMMANDS.md`, "sta_voltages"). Made by `create_sta_voltage_exception -corner c -cells {IP_*}`.
It needs `cells`, `instances` or both (`STA-SCN-016`).

| Property | Type | Meaning |
|---|---|---|
| `cells` | string list | The library cells, by name, as Tcl globs |
| `instances` | Instance list | Cells, or blocks for every cell in them |

### StaCellVariation

How much library cells' delays vary at a corner, for statistical timing (`COMMANDS.md`, "Statistical timing"). Made by
`create_sta_cell_variation -corner c -ratio 0.05`. A cell whose library has LVF tables uses those instead.

| Property | Type | Meaning |
|---|---|---|
| `cells` | string list | The library cells, by name or by `LIB/CELL`, as Tcl globs; empty: every cell |
| `early_late` | StaEarlyLate | The delays it is for: `EARLY`, `LATE` or `BOTH` |
| `rf` | StaRiseFall | The output transitions it is for: `RISE`, `FALL` or `BOTH` |
| `ratio` | double | The standard deviation as a fraction of the delay, from 0 to 1 (`STA-SCN-014`) |

### StaDepthDerate

A table of derates at a corner by how many cells a path goes through and how far apart they are
(`COMMANDS.md`, "Derates by depth and distance"). Made by `create_sta_depth_derate -corner c -early_late LATE
-depths {1 2 4} -values {1.12 1.08 1.05}`. It counts instead of the library's own table for a cell. What makes
no sense is refused (`STA-SCN-015`).

| Property | Type | Meaning |
|---|---|---|
| `cells` | string list | The library cells, by name or by `LIB/CELL`, as Tcl globs; empty: every cell |
| `kind` | StaArcKind | `CELL` or `NET`: what it derates. One for nets has no `cells` |
| `early_late` | StaEarlyLate | The delays it is for: `EARLY` or `LATE`, not `BOTH` |
| `rf` | StaRiseFall | The output transitions it is for: `RISE`, `FALL` or `BOTH` |
| `part` | StaPathPart | The part of a path it is for: `CLOCK`, `DATA` or `BOTH` |
| `depths` | double list | Numbers of cells, ascending; empty: it doesn't go by depth |
| `distances` | double list | Distances in microns, ascending; empty: it doesn't go by distance |
| `values` | double list | The derates: for each depth, one for each distance |

### StaScenario

| Field | Type | |
|---|---|---|
| `name` | string | Its name (`sta_scenario:NAME`) |
| `mode`, `corner` | StaMode, StaCorner | What it times, and where; both must exist (`STA-SCN-001`) |
| `setup`, `hold`, `drv` | bool | Its analyses: setup (max), hold (min), design-rule checks; on by default |
| `crosstalk`, `noise` | bool | Crosstalk delay and glitch analysis (`noise`: `sta_run` stores the failing glitches); off by default |
| `active` | bool | Whether `sta_run` times it; on by default. `sta_use_scenarios` sets them all |
| `crosstalk_ignores` | StaCrosstalkIgnore list | Nets that don't disturb each other |
| `delay_overrides`, `transition_overrides`, `check_overrides` | lists | Delays, transition times and check times given instead of calculated |

`current_sta_scenario` is the scenario that timing properties are of (Timing as properties, below);
`get_sta_scenarios` lists every one whichever is current.

### StaCrosstalkIgnore

Nets that don't disturb each other in one scenario's crosstalk, whatever their timing says:
`create_sta_crosstalk_ignore -scenario s -nets nets -neighbours nets`. It holds one way
round: make another for the other way. The coupling stays, as capacitance to ground.

| Field | Type | |
|---|---|---|
| `scenario` | StaScenario | Its scenario; deleting that deletes it |
| `nets` | Net list | The nets not disturbed |
| `neighbours` | Net list | The nets that don't disturb them |

Both lists need a net (`STA-SCN-012`). A net that is gone, or isn't in the linked design, is
left out with a warning (`STA-SI-002`).

### StaDelayOverride, StaTransitionOverride, StaCheckOverride

What you give in one scenario instead of a calculated value, or add to it. `COMMANDS.md`
(Overriding delays, transitions and checks) has how they combine. Deleting the scenario deletes
them.

| `StaDelayOverride` field | Type | |
|---|---|---|
| `scenario` | StaScenario | Its scenario |
| `kind` | StaArcKind | `CELL` or `NET`. Can't be updated |
| `from`, `to` | Pin | The cell's input and output, or the net's driver and load. Can't be updated |
| `from_port`, `to_port` | Port | A top port instead, for a net. Can't be updated |
| `rf` | StaRiseFall | The transition at its end: `RISE`, `FALL` or `BOTH`, the default |
| `min_max` | StaMinMax | The analysis: `MIN` (hold), `MAX` (setup) or `BOTH`, the default |
| `add` | bool | Added to the calculated delay instead of replacing it; off by default |
| `value` | time | The delay, or what is added; it can be negative |

| `StaTransitionOverride` field | Type | |
|---|---|---|
| `scenario` | StaScenario | Its scenario |
| `pin` or `port` | Pin, Port | Where. Can't be updated |
| `rf`, `min_max` | | As above |
| `value` | time | The transition time, measured between `transition_lower_pct` and `transition_upper_pct`; not negative |

| `StaCheckOverride` field | Type | |
|---|---|---|
| `scenario` | StaScenario | Its scenario |
| `check` | StaLibraryCheck | `SETUP`, `HOLD`, `RECOVERY`, `REMOVAL`, or `NOCHANGE_SETUP` and `NOCHANGE_HOLD`, before and after the pulse. Can't be updated |
| `from`, `to` | Pin | The clock pin (for a no-change check, the pin with the pulse) and the data pin. Can't be updated |
| `rf` | StaRiseFall | The data's transition: `RISE`, `FALL` or `BOTH`, the default |
| `add` | bool | Added to the library's time instead of replacing it; off by default |
| `value` | time | The time, or what is added; it can be negative |

## SPICE setups

How SPICE correlation simulates. Saved, undoable, made and changed with the generated
commands (`COMMANDS.md`, SPICE setups). Values out of range are refused (`STA-SPC-001`).
Changing one doesn't change timing.

### StaSpiceSetup

| Field | Type | |
|---|---|---|
| `name` | string | Its name (`sta_spice_setup:NAME`) |
| `simulator` | StaSpiceSimulator | `NGSPICE`, `XYCE`, `HSPICE` or `SPECTRE`: which results files STA reads, and the default command |
| `command` | string | The command that runs one deck, a Tcl list that no shell reads. `%deck`, `%log` and `%dir` stand for the deck, its log and their directory; `%deck` must be there. Unset: `ngspice -b -o %log %deck` or `Xyce -l %log %deck`; the other simulators need one (`STA-SPC-003`) |
| `cell_netlists` | string list | Files with a `.subckt` for each cell, SPICE or CDL; they may `.include` others |
| `options` | string list | Lines added to every deck as they are |
| `step` | time | The transient analysis's time step; default 1 ps |
| `time_limit` | double | Seconds of real time one simulation may take; default 600 |
| `pushout` | double | How much later than with ample margin a register's output may switch when a constraint is measured, as a fraction of that delay; default 0.1 |
| `glitch_threshold` | double | The largest glitch on a register's output that a hold or removal measurement allows, as a fraction of the supply voltage; default 0.1 |
| `resolution` | time | How closely a constraint is measured; default 0.5 ps |
| `models`, `corners`, `supplies`, `pin_maps` | lists | Its children, below; deleting the setup deletes them |

A relative file name, and a command's program with a `/` in it, is relative to the
directory `le_shell` runs in when the setup is used.

### Its children

| Class | Fields |
|---|---|
| `StaSpiceModel` | `file` and `section`: a device model file, and the section of it that is read (`.lib`); without a section, the whole file (`.include`). Read in the order they were made |
| `StaSpiceCorner` | `corner` (a StaCorner), `section`, `temperature`: at that corner, `section` replaces the section of every model that has one, and `temperature` (Celsius) the corner's own. One for each corner. The corner can't be deleted while a setup names it (`STA-SPC-002`) |
| `StaSpiceSupply` | `supply`, `node`: the node that the netlists have for a supply net |
| `StaSpicePinMap` | `cell`, `pin`, `spice_pin`: the `.subckt` port of a Liberty pin or pg_pin that the netlists name otherwise |

## Voltage models

### StaVoltageModel

How well libraries that differ only in voltage interpolate between their voltages, measured on them
(`COMMANDS.md`, "Voltage models"). Made by `sta_analyze_voltage_scaling`,
`sta_run_spice_library_check -voltages` and `sta_set_voltage_model`; there is no
`create_sta_voltage_model`. There is one for each set of libraries and supplies. `update_sta_voltage_model` can
raise its margins, and nothing else. Saved, undoable. It names its libraries, which aren't
saved: it counts only while they are loaded with the contents they had (`STA-UPF-022`).

| Field | Type | |
|---|---|---|
| `library_names`, `library_files`, `library_hashes` | string lists | The libraries, the one with the lowest voltage first; the file each was read from, and the SHA-256 of what it held, when the model was made |
| `rails` | string list | The supplies, as in the libraries' `voltage_map`, that have the voltage; empty when it is their `nom_voltage` |
| `voltage_min`, `voltage_max` | voltage | What it is for |
| `max_gap` | voltage | The furthest that two libraries may be apart to interpolate between them |
| `method` | `StaVoltageMethod` (LINEAR, LOG) | How to interpolate delays and transition times |
| `source` | `StaVoltageModelSource` (LEAVE_ONE_OUT, SPICE) | What the errors were measured against |
| `run_directory` | string | With SPICE, the directory of its decks and results |
| `made_by` | string | The command that measured them |
| `delay_median`, `delay_p95`, `delay_max` | double | The errors of delays, as a fraction of the real value: the median, the one that 95 % stay below, and the largest |
| `delay_too_high` | double | The share of interpolated delays that is above the real value |
| `slew_...`, `capacitance_...` | double | The same of transition times and of pin capacitances; the latter unset when none was measured |
| `constraint_median`, `constraint_p95`, `constraint_max` | time | Of setup, hold and other constraint times, as times; unset when none was measured. `constraint_too_high` as above |
| `early_margin`, `late_margin` | double | How much earlier and later interpolated delays and transition times are taken, as a fraction of them |
| `cells`, `points` | int | How many cells were measured, and how many values compared |

## Modes and constraints

### StaMode

A timing mode: one SDC setup. `sta_read_sdc` and `sta_sdc_eval` make the mode
they name (`default` without `-mode`); the general SDC commands set its fields.
Saved, undoable. `create_sta_mode -name m` makes one with SDC's default units. A
scenario's mode can't be deleted (`STA-SCN-003`). Each constraint class (STA-032…035) is a child list of it.

| Commands | |
|---|---|
| `get_sta_modes` | Every mode, whichever is current |
| `current_sta_mode [sta_mode:NAME]` | The current mode (empty when none is set); with a token, sets it. The constraint gets without `-of` (`get_sta_clocks`) list only its constraints, none when no mode is current, and short tokens (`sta_clock:CLK`) resolve in it. STA never sets it |
| `update_sta_mode sta_mode:NAME -<field> value` | Changes a field, with STA's checks (`STA-SDC-012`, `-013`) |
| `delete_sta_mode sta_mode:NAME` | Deletes it and its constraints |

| Field | Type | |
|---|---|---|
| `name` | string | Its name |
| `power_state` | string | The UPF power state it's timed in, `TABLE.STATE` or `OBJECT.STATE`; empty for none: everything is on. See [Power states](COMMANDS.md#power-states) |
| `sdc_files` | string list | The SDC files read into it, in order |
| `sdc_version` | string | The last file's `sdc_version` (2.2 when not set) |
| `time_unit`, `capacitance_unit`, `resistance_unit`, `voltage_unit`, `current_unit`, `power_unit` | double | SI value of one unit of its SDC numbers (`set_units`): 1e-9, 1e-12, 1e3, 1, 1e-3, 1e-3 by default |
| `hierarchy_separator` | string | `set_hierarchy_separator`; `/` by default |
| `current_design` | Design | `current_design`; unset until given |
| `current_instance` | string | `current_instance`, the instance names are relative to; empty for the top |
| `last_sequence` | int | The sequence number of its newest constraint |

Every constraint class has `mode` (its StaMode), `source` (`file:line` of the
command that made it; in a proc, also the line that called it: `procs.sdc:4 (from top.sdc:12)`) and `sequence` (its order in the mode), and no generated
create command: its SDC command makes it.

### Clock constraints

Made by the clock commands (`COMMANDS.md`, Clocks); each is a child of its StaMode,
with `mode`, `source` and `sequence`. Updated with `update_sta_*` (STA's checks
apply) and deleted with `delete_sta_*`. Times are SI in C++, the session's units in
Tcl.

Most classes name what they apply to with these fields (the ones they take):
`clocks` (clock names), `pins` (Pin occurrences), `ports`, `cells` (Instance
occurrences), `nets` (Net occurrences), and `objects` (every object's full name as
the command named it, kept to report one that no longer resolves).

| Class | Generated commands | Fields besides the targets |
|---|---|---|
| `StaClock` | `get_sta_clocks`, `update_sta_clock`, `delete_sta_clock` | `name`; `period`; `waveform`; `source_pins`, `source_ports`, `source_objects`; `add`; `comment`; `generated`, `master_clock`, `master_pin`, `master_port`, `master_object`, `divide_by`, `multiply_by`, `duty_cycle`, `invert`, `preinvert`, `edges`, `edge_shift`, `combinational` |
| `StaClockLatency` | `get_sta_clock_latencies` … | `value`, `rf`, `min_max`, `source_latency`, `early_late`, `dynamic`, `for_clocks` |
| `StaClockUncertainty` | `get_sta_clock_uncertainties` … | `value`, `setup_hold`, `from_clocks`, `from_rf`, `to_clocks`, `to_rf`, `rf` |
| `StaClockTransition` | `get_sta_clock_transitions` … | `value`, `rf`, `min_max` (clocks only) |
| `StaPropagatedClock` | `get_sta_propagated_clocks` … | (targets only) |
| `StaClockGroups` | `get_sta_clock_groups`, `update_sta_clock_groups`, `delete_sta_clock_groups` | `name`, `kind`, `groups` (one Tcl list of clock names per group), `allow_paths`, `comment` |
| `StaClockSense` | `get_sta_clock_senses` … | `sense`, `data` |
| `StaIdealNetwork` | `get_sta_ideal_networks` … | `no_propagate` |
| `StaIdealLatency`, `StaIdealTransition` | `get_sta_ideal_latencies`, `get_sta_ideal_transitions` … | `value`, `rf`, `min_max` |
| `StaClockGatingCheck` | `get_sta_clock_gating_checks` … | `setup`, `hold` (optional), `rf`, `active` (`high`, `low` or empty) |
| `StaMinPulseWidth` | `get_sta_min_pulse_widths` … | `value`, `level` (`high`, `low` or empty) |
| `StaMaxTimeBorrow` | `get_sta_max_time_borrows` … | `value` |
| `StaClockJitter` | `get_sta_clock_jitters` … | `cycle`, `duty_cycle` (optional) |

Enums: `StaRiseFall` (BOTH, RISE, FALL), `StaMinMax` (BOTH, MIN, MAX),
`StaEarlyLate`, `StaSetupHold`, `StaClockGroupsKind`, `StaClockSenseKind`.

### I/O and environment constraints

Made by the I/O and environment commands (`COMMANDS.md`); targets as above, plus
`lib_cells` and `lib_pins` (full names; libraries aren't saved).

| Class | Fields besides the targets |
|---|---|
| `StaIoDelay` | `output`, `value`, `clock`, `clock_fall`, `level_sensitive`, `rf`, `min_max`, `add_delay`, `network_latency_included`, `source_latency_included`, `reference_pin`, `reference_object` |
| `StaPortLoad` | `value` (capacitance), `pin_load`, `wire_load`, `subtract_pin_load`, `rf`, `min_max` |
| `StaDrivingCell` | `lib_cell`, `library`, `pin`, `from_pin`, `input_transition_rise`, `input_transition_fall`, `dont_scale`, `no_design_rule`, `clock`, `clock_fall`, `rf`, `min_max` |
| `StaDrive` | `value` (resistance), `rf`, `min_max` |
| `StaInputTransition` | `value`, `clock`, `clock_fall`, `rf`, `min_max` |
| `StaFanoutLoad`, `StaPortFanoutNumber` | `value` |
| `StaResistance` | `value`, `min_max` (nets) |
| `StaDrvLimit` | `kind` (`StaDrvKind`: MAX_TRANSITION, MAX_CAPACITANCE, MIN_CAPACITANCE, MAX_FANOUT), `value` (SI: seconds, farads, or a count), `clock_path`, `data_path`, `rf`; `objects` starts with `[current_design]` for a design-wide limit |
| `StaCaseAnalysis` (`get_sta_case_analyses`) | `value` (`StaCaseValue`: ZERO, ONE, RISING, FALLING, DONT_CARE), `logic` (made by `set_logic_*`) |
| `StaDisableTiming` | `from_pin`, `to_pin` |
| `StaDataCheck` | `from_pins`, `from_ports`, `from_objects`, `from_rf`, `to_pins`, `to_ports`, `to_objects`, `to_rf`, `setup_hold`, `clock`, `value` |
| `StaException` | `kind` (`StaExceptionKind`: FALSE_PATH, MULTICYCLE, MAX_DELAY, MIN_DELAY, GROUP_PATH), `setup_hold`, `rf`, `start`, `end`, `multiplier`, `value` (time), `ignore_clock_latency`, `probe`, `comment`, `group`, `default_group`; child list `points` |
| `StaExceptionPoint` (child of `StaException`) | `role` (`StaPointRole`: FROM, THROUGH, TO), `through_index` (order among the throughs, from 0), `rf`, `clocks`, `pins`, `ports`, `cells`, `nets`, `objects`. `get_properties $e .points.pins` lists an exception's pins |
| `StaPathGroup` | `name` (unique in its mode), `weight` |
| `StaOperatingConditions` (`get_sta_operating_conditions`) | `condition`, `max_condition`, `min_condition`, `library`, `max_library`, `min_library`, `analysis_type` (`StaAnalysisType`: NONE, SINGLE, BC_WC, ON_CHIP_VARIATION), `cells` |
| `StaWireLoadSetting` | `kind` (`StaWireLoadKind`: MODEL, MODE, MIN_BLOCK_SIZE, SELECTION_GROUP), `name`, `library`, `min_max`, `wire_load_mode` (`StaWireLoadMode`: TOP, ENCLOSED, SEGMENTED), `block_size`, `cells`, `ports` |
| `StaVoltage` | `supplies` (names), `value`, `min_value` (optional) |
| `StaVoltageArea` | `name` (unique in its mode), `coordinates` (microns), `guard_band_x`, `guard_band_y`, `cells` |
| `StaLevelShifterRule` | `rule` (`StaLevelShifterRuleKind`: ALL, LOW_TO_HIGH, HIGH_TO_LOW), `threshold_voltage`, `threshold_percent`; one per mode |
| `StaDesignLimit` | `kind` (`StaDesignLimitKind`: MAX_DYNAMIC_POWER, MAX_LEAKAGE_POWER, MAX_AREA), `value` (watts, or library area units) |
| `StaDerate` | `value`, `early_late`, `rf`, `cell_delay`, `net_delay`, `cell_check`, `clock`, `data`, `static_delay`, `dynamic_delay`, `increment`, `min_period`, `min_pulse_width`, `aocvm_guardband`, `pocvm_guardband`, `pocvm_coefficient_scale_factor`, `pocvm_subtract_sigma_factor_from_nominal` |

## Results

What `sta_run` found (`COMMANDS.md`), as it was then. Only that command makes these
objects. They aren't saved, `undo` doesn't touch them, and a later update deletes them
except as the option `result_retention` says. A design that no longer has an object leaves the
reference to it empty; the names stay.

`get_sta_paths` gives the paths of every snapshot there is; `-of $snapshot` those of one. So do the other `get_` commands.

### StaSnapshot

`get_sta_snapshots`, `delete_sta_snapshot`, and `update_sta_snapshot $s -keep true`, the one field that can be changed.

| Field | Type | |
|---|---|---|
| `name` | string | `update_` and its number, as in `sta_snapshot:update_3` |
| `number` | int | A later snapshot has a higher one |
| `command` | string | The command that made it |
| `design` | Design | The design that was timed |
| `timing_version` | int | Which state of the design and its constraints it is of; it grows with every change |
| `scenarios` | list of StaScenario | The scenarios timed |
| `setup`, `hold`, `pulse_width`, `period`, `skew` | bool | Which checks were asked for: `-check`, or its default |
| `unchecked_clock_pins` | int | How many pins have a limit on a pulse, period or skew that no clock was checked against in some scenario, because its pulse isn't known |
| `count`, `per_endpoint` | int | The most paths or clock checks for each scenario, kind of check and path group, and of those to one endpoint; 0 without paths |
| `groups` | list of string | `-in_group`; empty for all path groups |
| `slack_below` | time, optional | `-slack_below` |
| `distinct_routes` | bool | `-distinct_routes` |
| `path_recalc` | `StaPathRecalc` | Which of its paths were timed again on their own: OFF, LISTED or WORST |
| `keep` | bool | Later updates don't delete it |
| `summaries`, `paths`, `clock_checks` | child lists | Its `StaSummary`, `StaPath` and `StaClockCheck` objects |
| `glitch_scenarios` | list of StaScenario | The scenarios whose glitches were worked out: those with glitch analysis on and coupling capacitances |
| `max_violations`, `violations` | int, child list | The most violations it has for each scenario and kind, and everything that fails |
| `glitches` | child list | Its `StaGlitch` objects |
| `stale` | 0 or 1, worked out when read | Whether the netlist, constraints, scenarios, libraries, parasitics or options changed since, or another design is the one to time now. Undoing the change leaves it 1. |

### StaSummary

One for each scenario, check and path group that has endpoints: `get_sta_summaries`.

| Field | Type | |
|---|---|---|
| `snapshot`, `scenario` | StaSnapshot, StaScenario | |
| `group` | string | |
| `check` | `StaSummaryCheck` | SETUP (with recovery), HOLD (with removal), or a clock check: HIGH_PULSE_WIDTH, LOW_PULSE_WIDTH, PERIOD or SKEW |
| `worst_slack` | time | The worst slack; positive when every endpoint passes |
| `total_negative_slack` | time | The sum of the endpoints' negative slacks |
| `failing_endpoints`, `endpoints` | int | For a clock check, how many pins; a pin counts once, in the group of its worst clock |

### StaPath

`get_sta_paths`: by scenario, setup before hold, by kind of check, by path group, the worst first.
Times are after the launching edge unless the table says otherwise.

| Field | Type | |
|---|---|---|
| `snapshot`, `scenario` | StaSnapshot, StaScenario | |
| `group` | string | |
| `check` | `StaPathCheck` | SETUP or HOLD |
| `check_kind` | `StaCheckKind` | SETUP, HOLD, RECOVERY, REMOVAL, CLOCK_GATING_SETUP, CLOCK_GATING_HOLD, DATA_SETUP, DATA_HOLD, NOCHANGE_SETUP, NOCHANGE_HOLD, OUTPUT_SETUP, OUTPUT_HOLD |
| `slack`, `arrival`, `required` | time | |
| `start`, `end` | string | The pin's or port's name |
| `start_pin`, `start_port`, `end_pin`, `end_port` | Pin or Port | One of each two is set |
| `start_rf`, `end_rf` | `StaRiseFall` | |
| `start_type` | `StaPathStart` | REGISTER, INPUT, CLOCK (used as data) or LATCH (data that came while it was open) |
| `start_clock`, `end_clock` | string | Names; empty for none |
| `start_clock_rf`, `end_clock_rf` | `StaRiseFall` | |
| `start_clock_time` | time | The launching edge's own time |
| `start_clock_arrival`, `end_clock_arrival` | time | Each clock's arrival after its edge; for a data check, when the other data arrives |
| `end_clock_period` | time | |
| `available` | time | From the launching edge to the capturing one, or what `set_max_delay` or `set_min_delay` gives |
| `by_delay_exception`, `delay_exception`, `ignores_clock_latency` | bool, StaException, bool | That `set_max_delay` or `set_min_delay` |
| `input_delay`, `uncertainty`, `shared_clock_credit` | time | |
| `check_value`, `check_derate`, `library_check` | time, number, bool | The library's setup or hold time with its derate, or the output delay |
| `check_overridden` | bool | Whether a `StaCheckOverride` gave `check_value` or added to it |
| `graph_slack` | time, optional | The slack it had before it was timed again on its own (`COMMANDS.md`, "Paths timed on their own"), which summaries and violations go by; no value when it wasn't |
| `sigmas`, `slack_sigma` | number, time | With statistical timing, how many standard deviations worse than its mean the slack is, and its standard deviation; else 0 |
| `arrival_sigma`, `end_clock_sigma`, `check_sigma`, `shared_clock_sigma` | time | The standard deviations of `arrival`, `end_clock_arrival` and `check_value`, and the part both clocks share, which `slack_sigma` leaves out |
| `slack_skewness`, `arrival_skewness` | time | The skewness of the slack and of `arrival` where the library has moments, as Liberty gives it: the cube root of the third central moment. A negative one of the slack has its longer tail towards less slack |
| `borrowed`, `borrowed_before` | time | How long after the latch at the end, and at the start, opened its data came |
| `latch_opens`, `borrow_limit` | time, optional | When the latch at the end opens; its `set_max_time_borrow` |
| `borrow_limit_cost` | time | By how much that limit makes the data required earlier |
| `against`, `against_rf` | string, `StaRiseFall` | A data check's other pin |
| `start_clock_source_latency`, `end_clock_source_latency`, `start_clock_master_latency`, `end_clock_master_latency` | time | Source latencies of the clocks, and of the clocks they are generated from |
| `start_clock_propagated`, `end_clock_propagated` | bool | Whether the clock's network has its delays; else it is ideal |
| `steps` | child list | The pins from start to end |
| `start_clock_steps`, `end_clock_steps` | child lists | The clocks' ways to the start and the end |
| `start_master_steps`, `end_master_steps` | child lists | The ways to a generated clock's source from its master's |
| `stale` | 0 or 1, worked out when read | As the snapshot's |

### StaClockCheck

`get_sta_clock_checks`: a clock's pulse width or period at a pin, or its skew between two pins of a
cell, against the limit there; each pin's worst clock. They are listed by scenario, by kind, by
clock, the worst first. `sta_clock_pulses` (`COMMANDS.md`) says how they are worked out.

| Field | Type | |
|---|---|---|
| `snapshot`, `scenario` | StaSnapshot, StaScenario | |
| `group` | string | The clock's path group |
| `kind` | `StaClockCheckKind` | HIGH_PULSE_WIDTH, LOW_PULSE_WIDTH, PERIOD or SKEW |
| `slack` | time | |
| `clock`, `clock_period` | string, time | The clock's name and period |
| `start`, `end` | string | The pin's or port's name; both the same but for a skew, which starts at the pin it is measured from |
| `start_pin`, `start_port`, `end_pin`, `end_port` | Pin or Port | One of each two is set |
| `start_rf`, `end_rf` | `StaRiseFall` | The transitions there; for a period, the clock's edges |
| `start_clock_rf`, `end_clock_rf` | `StaRiseFall` | The clock's edges at its source |
| `between_edges` | time | From the first edge to the second, at the source |
| `start_clock_arrival`, `end_clock_arrival` | time | Each edge's arrival after its own time; 0 for a period |
| `shared_clock_credit`, `jitter` | time | What the shared part of the clock's ways gives back, and `set_clock_jitter` takes |
| `variation` | time | What statistical timing takes for how much the clock's delays vary; 0 without it |
| `limit` | time | The shortest pulse or period, or the largest skew |
| `limit_from`, `limit_cell` | `StaClockLimit`, string | What the limit was set on (LIBRARY, DESIGN, CLOCK, CELL, PIN), and that cell's name |
| `start_clock_source_latency`, `end_clock_source_latency`, `start_clock_master_latency`, `end_clock_master_latency` | time | Source latencies of the clock at each edge, and of the clock it is generated from |
| `start_clock_propagated`, `end_clock_propagated` | bool | Whether the clock's network has its delays; else it is ideal |
| `start_clock_steps`, `end_clock_steps` | child lists | The clock's way to each end; none for a period |
| `start_master_steps`, `end_master_steps` | child lists | The ways to a generated clock's source from its master's |
| `stale` | 0 or 1, worked out when read | As the snapshot's |

The slack of a pulse or period is `between_edges` + `end_clock_arrival` - `start_clock_arrival` +
`shared_clock_credit` - `jitter` - `variation` - `limit`. A skew's is `limit` - `between_edges` -
`end_clock_arrival` + `start_clock_arrival` + `shared_clock_credit` - `jitter` - `variation`.

### StaPathStep

One pin of a path or of a clock's way, read through its path or clock check: `get_properties $path .steps.name`.

| Field | Type | |
|---|---|---|
| `path`, `start_clock_of`, `end_clock_of`, `start_master_of`, `end_master_of` | StaPath | One of these or of the next is set: it says which of the path's lists it is in |
| `check_start_clock_of`, `check_end_clock_of`, `check_start_master_of`, `check_end_master_of` | StaClockCheck | The same for a clock check's lists |
| `name`, `pin`, `port` | string, Pin, Port | |
| `net_name`, `net` | string, Net | The net it is on |
| `cell` | string | The library cell; empty for a port |
| `rf` | `StaRiseFall` | |
| `arrival` | time | After the launching edge |
| `delay`, `derate` | time, number | The delay from the point before, with its derate in it |
| `through_cell` | bool | Whether that is a cell's delay; else a net's |
| `arrival_sigma`, `delay_sigma` | time | With statistical timing, the standard deviations of `arrival` and `delay` |
| `crosstalk`, `ideal_latency` | time | The parts of `delay` that are crosstalk, and an ideal clock network's latency |
| `parasitics` | bool | Whether `delay` is over a net with parasitics |
| `overridden` | bool | Whether a `StaDelayOverride` gave `delay` or added to it |
| `slew` | time | Between the thresholds of `transition_lower_pct` and `transition_upper_pct` |
| `capacitance` | capacitance, optional | What it drives, wire and pins |
| `fanout` | int | How many pins the net it drives goes to |
| `delay_calculation` | StaDelayCalculation, optional | How `delay` was worked out: only after `sta_run -delay_calculation`, and not on a way's first step or an ideal clock network |

### StaDelayCalculation

How the delay from one step to the next was worked out, with the numbers `sta_explain_delay` shows:
`get_properties $step .delay_calculation`.

| Field | Type | |
|---|---|---|
| `step` | StaPathStep | The step the delay is to |
| `from_rf`, `input_slew` | `StaRiseFall`, time | The transition at the step before, and its time |
| `delay`, `slew` | time | The delay, before derates and what an override adds, and the transition time at the step |
| `arc`, `when` | string | Of a cell's delay, the timing type of its library arc and that arc's condition; empty for a net's |
| `load`, `load_near`, `load_far`, `wire_resistance` | capacitance, resistance | Of a cell's delay, what it drives: in all, then before and behind the wire's resistance |
| `delay_capacitance`, `slew_capacitance` | capacitance | The single capacitances the delay and the transition time were looked up at |
| `delay_passes`, `slew_passes`, `settled` | int, bool | How many passes these took (0 without wire resistance), and whether they settled |
| `extrapolated` | bool | Whether a table was read outside its range |
| `driver_resistance` | resistance | The resistance the cell drives like |
| `mean_shift` | time | How much later than the delay in its tables the library says the mean is (`lvf_moments`); `delay` has it |
| `elmore`, `wire_response` | time (optional), string | Of a net's delay, its Elmore delay and how the wire was modelled; unset and empty without wire resistance |
| `crosstalk_delay`, `crosstalk_slew` | time | The parts of `delay` and `slew` that are crosstalk |
| `neighbours` | child list | The nets whose switching disturbs it, the one with the most noise first |

### StaDelayNeighbour

A net that disturbs a delay, read through its calculation: `get_properties $how .neighbours.net_name`.

| Field | Type | |
|---|---|---|
| `calculation` | StaDelayCalculation | |
| `net_name`, `net` | string, Net | Empty and unset for the neighbours nobody knows, all together, and for the small ones together |
| `net_count` | int | How many nets it is: 1, or all the small ones; 0 for those nobody knows |
| `coupling` | capacitance | Its coupling capacitance to the disturbed net |
| `noise` | number | The height of its noise alone, as a fraction of the disturbed net's swing |
| `start` | time, optional | When it starts to switch for the worst delay, after the net's driver does; unset when it never does then |

### StaGlitch

`get_sta_glitches`: a glitch that is higher than its receiver bears and doesn't die out in the gates behind it, as `sta_glitches`
works it out (`COMMANDS.md`), in the scenarios with glitch analysis on. Each receiver has at most one of each type
in a scenario. They are listed by scenario, the least slack first.

| Field | Type | |
|---|---|---|
| `snapshot`, `scenario` | StaSnapshot, StaScenario | |
| `type` | `StaGlitchType` (LOW_UP, HIGH_DOWN, HIGH_UP, LOW_DOWN) | The level the net has, and where the glitch goes |
| `net_name`, `net` | string, Net | The net it is on |
| `receiver`, `receiver_pin`, `receiver_port` | string, Pin, Port | What receives it; one of the last two is set |
| `slack` | voltage | `limit` less `height`: negative |
| `height`, `limit` | voltage | Its height there, and the highest one the receiver bears |
| `limit_from` | `StaGlitchLimit` (LIBRARY_TABLE, LIBRARY_CURVE, GLITCH_MIN_HEIGHT) | Where the limit is from |
| `reaches` | string | The first pin or port it gets to where it may do harm, or beyond which it can't be followed: the receiver itself if that is one. Empty with `follow_glitches` off |
| `width` | time | How long it is above half its height |
| `holding_resistance` | resistance | What the net's driver holds it through |
| `neighbours` | child list | The nets that make it, the one that adds most first |
| `stale` | 0 or 1, worked out when read | As the snapshot's |

### StaNeighbour

A net with a part in a glitch, read through it: `get_properties $glitch .neighbours.net_name`.

| Field | Type | |
|---|---|---|
| `glitch` | StaGlitch | |
| `net_name`, `net` | string, Net | |
| `adds`, `alone` | voltage | What it adds to the glitch's height, and the height of its noise alone |
| `coupling` | capacitance | Its coupling to the glitch's net |

### StaViolation

`get_sta_violations`: everything that fails in a snapshot, as `sta_failures` lists it for one scenario. Each
endpoint, pin or receiver has at most one of each kind in a scenario. They are listed by
scenario, by kind in the order below, the least slack first. The snapshot's `max_violations` is
the most it has of each kind in each scenario.

| Field | Type | |
|---|---|---|
| `snapshot`, `scenario` | StaSnapshot, StaScenario | |
| `kind` | `StaViolationKind` | SETUP (output delays too), RECOVERY, CLOCK_GATING_SETUP, DATA_SETUP, NOCHANGE_SETUP, HOLD (output delays too), REMOVAL, CLOCK_GATING_HOLD, DATA_HOLD, NOCHANGE_HOLD, HIGH_PULSE_WIDTH, LOW_PULSE_WIDTH, PERIOD, SKEW, MAX_TRANSITION, MAX_CAPACITANCE, MIN_CAPACITANCE, MAX_FANOUT, GLITCH_LOW_UP, GLITCH_HIGH_DOWN, GLITCH_HIGH_UP, GLITCH_LOW_DOWN |
| `name`, `pin`, `port` | string, Pin, Port | Where it fails; one of the last two is set |
| `net_name`, `net` | string, Net | The net it is on |
| `slack` | number, in `unit` | Negative |
| `actual`, `limit` | number, in `unit`, optional | What there is, and what it has to keep to; unset for a path's check |
| `unit` | string | The session's unit when it was stored, such as `ns`; empty for a fanout. The kinds have different ones, so these numbers don't follow `set_user_units` |
| `path` | StaPath, optional | The worst path to it, where the snapshot has that |
| `clock_check` | StaClockCheck, optional | The clock's check, where the snapshot has that |
| `glitch` | StaGlitch, optional | The glitch |
| `stale` | 0 or 1, worked out when read | As the snapshot's |

### StaCorrelationRun

`get_sta_correlation_runs`: what the SPICE decks of one directory measured
(`sta_run_spice_correlation`, `sta_run_spice_library_check`, `sta_read_spice_correlation`). A directory has one, the last.
`sta_run` doesn't delete them; `delete_sta_correlation_run` does.

| Field | Type | |
|---|---|---|
| `name` | string | `decks_1`, `decks_2`... |
| `directory` | string | The decks' directory, absolute |
| `setup` | string | The name of the SPICE setup they were made with |
| `decks`, `missing` | int | How many decks there are, and how many couldn't be made |
| `results` | child list | In the order of `manifest.tcl` |

### StaCorrelationResult

`get_sta_correlation_results`: one value that a deck measures.

| Field | Type | |
|---|---|---|
| `run` | StaCorrelationRun | |
| `deck`, `measure` | string | The deck's file, and the value's name in it |
| `quantity` | `StaCorrelationQuantity` (DELAY, SLEW, ARRIVAL, MARGIN, CROSSTALK, GLITCH_HEIGHT, GLITCH_WIDTH) | From one pin to the next; the transition time at a pin; from the deck's first pin; a setup, hold, recovery or removal time; what neighbours add to the delay to a pin, negative for less; a glitch's height; or how long it is above half of that |
| `scenario_name` | string | The deck's scenario; empty for a library cell on its own |
| `path` | StaPath | The stored path it is of; unset when none matches, once it is deleted, or for a glitch or a library cell |
| `glitch` | StaGlitch | The stored glitch, likewise |
| `from_name`, `from_rf`, `to_name`, `to_rf` | string, StaRiseFall | The pins it is between, and their transitions |
| `sta_value`, `spice_value` | time | STA's, without derates, and without crosstalk but in decks of it, and the simulator's (unset when it has none) |
| `error` | time | `sta_value` less `spice_value` |
| `sta_voltage`, `spice_voltage`, `voltage_error` | voltage | The same for a GLITCH_HEIGHT, whose times are unset; these are unset for the others |
| `relative_error` | double | That as a fraction of the simulator's value; unset for a MARGIN, which may be near 0 |
| `slack` | time | For a MARGIN, the path's slack with the simulator's value in place of the library's; unset for a library cell |
| `library_name`, `cell_name` | string | The library and cell that `sta_run_spice_library_check` simulated on its own; empty for a path |
| `library_above`, `voltage` | string, voltage | With its `-voltages`: the second library, of the higher voltage, and the voltage between them. `sta_value` is interpolated |
| `condition` | string | The arc's `when` there |
| `input_slew`, `related_slew`, `load` | time, time, capacitance | Where in the library's tables: the input's transition time (for a MARGIN the constrained pin's, and the related pin's), and the output's load. Unset for a path |
| `message` | string | Why there is no value from the simulator |

## Timing as properties

Timing at pins, nets and cells is read like any other property, worked out when it is read:

```tcl
get_properties pin:u1/A .sta_setup_slack
get_pins -of [get_instances **] -filter {.sta_setup_slack < 0}
report_properties net:n1
current_sta_scenario sta_scenario:slow        ;# of this scenario from now on
```

- They are of the current scenario (`current_sta_scenario`), active or not. Without one they are the worst
  of the active scenarios.
- Reading one brings timing up to date first, as a report does, so the first one read may take as long as
  `sta_run`; after that only edits cost anything. Nothing is stored in the database.
- An object has no value when there is no scenario, when it isn't in the design being timed, or when timing fails.
  `sta_message_counts` then has the reason, and the next sta command prints it. So look there before
  taking an empty `-filter` for a clean design.
- Without a Liberty cell nothing says how a pin switches, what it weighs or whether paths end there, though
  timing goes on with 0. Slews, crosstalk, capacitances, `sta_load`, `sta_starts_paths` and
  `sta_ends_paths` have no value then rather than a 0, unless something else gives one (a `set_load`,
  extracted wires, an override). A slew also has none behind such a cell.
- Values are in user units, numbers in `-filter` too. Late analysis (setup) and early analysis (hold) are named
  after their checks.

On a **Pin** of a leaf cell and a **Port** of the design:

| Property | |
|---|---|
| `sta_setup_slack`, `sta_hold_slack` | The worst slack of the paths through it. At an endpoint that fails (or is below `shared_clock_credit_below`) it is the one in the reports. Elsewhere clock reconvergence pessimism is still in it, so a path may be better, never worse. None on a clock's own network |
| `sta_setup_arrival`, `sta_hold_arrival` | When data gets here on the path with that slack, after its launching clock edge; where nothing is checked, the latest and the earliest |
| `sta_setup_required`, `sta_hold_required` | The latest and the earliest it may, on that path. With statistical timing the slack is worse than the difference by the path's deviation |
| `sta_setup_slew_rise`, `sta_setup_slew_fall` | The slowest transition times, as `StaPathStep.slew`; 0 where nothing arrives |
| `sta_hold_slew_rise`, `sta_hold_slew_fall` | The quickest |
| `sta_setup_crosstalk`, `sta_hold_crosstalk` | The most that crosstalk adds to the net's delay to it, and takes off, as a negative time |
| `sta_clocks` | List of the clocks whose network it is in |
| `sta_constant` | 0 or 1 where case analysis or a tie cell holds it there |
| `sta_starts_paths`, `sta_ends_paths` | Whether paths start here (inputs, registers' clock pins), and whether checked ones end here |
| `sta_capacitance` | Its own capacitance |
| `sta_load` | What it drives, wire and pins |
| `sta_liberty_pin` | Pins only: its `liberty_pin` token |

On an **Instance** of a leaf cell:

| Property | |
|---|---|
| `sta_setup_slack`, `sta_hold_slack` | The worst of its pins |
| `sta_liberty_cell` | Its `liberty_cell` token |

On a **Net**, for the whole net across the hierarchy, in late analysis:

| Property | |
|---|---|
| `sta_setup_slack`, `sta_hold_slack` | The worst slack of the paths over it |
| `sta_capacitance` | All of it: the two below |
| `sta_wire_capacitance`, `sta_pin_capacitance` | Its wire's, and its pins' and ports' |
| `sta_coupling_capacitance` | The part of its extracted wire that is to other nets, before the coupling factor |
| `sta_fanout` | How many pins it goes to |
| `sta_rc_source` | `parasitics:SOURCE`, or `none` for a net timed without RC |

Supplies, from the power intent and the netlist's power connections (`sta_supplies` in
[`COMMANDS.md`](COMMANDS.md) says how). They need a design that links, but no scenario, and have no
value where the supply isn't known:

| Property | |
|---|---|
| `sta_power_supply`, `sta_ground_supply` | Of a **Pin** or a **Port** of the design: the names of the supplies its signal switches between. Of a power pin: its own supply, as the one or the other |
| `sta_power_domain` | Of an **Instance**, a cell or a block: its `upf_power_domain` token |
| `sta_supplies` | Of an **Instance** of a leaf cell: a list of its power pins and their supplies, in turn (`VDD VDD_AON VSS VSS`) |

On sta's own classes:

| Property | |
|---|---|
| `StaScenario`: `setup_worst_slack`, `setup_total_negative_slack`, `setup_failing_endpoints`, and `hold_…` | As the scenario is now, of all path groups (`StaSummary` is as `sta_run` found it). Active scenarios and the current one only |
| `StaClock`: `sinks` | How many register and latch pins it gets to |
| `StaClock`: `earliest_arrival`, `latest_arrival`, `skew` | When it gets to the first and the last of them, after its edge, and the most between the two for one of its edges |
| `StaAnalysis`: `timing_version` | Grows with every change of something timing depends on, undo too |

## Messages

### StaMessage

`get_sta_messages`: one for each message id that STA's commands gave in this session (`MESSAGES.md`),
such as `sta_message:STA-DLY-002`. It is up to date after every STA command. An error that stops a command is
Tcl's error, not one of these. `sta_reset` deletes them.

| Field | Type | |
|---|---|---|
| `name` | string | The id |
| `severity` | `StaMessageSeverity` (INFO, WARNING, ERROR) | |
| `count`, `printed` | int | How often it was given, and how often of those it was printed |
| `first_text`, `first_source` | string | What the first one says, and the file and line it is about |
| `muted` | bool | Whether `sta_mute` stops it from being printed |
| `limit` | int | How often it is printed at most (`sta_set_message_limit`) |
