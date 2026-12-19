# sta database objects

Every STA object is a Layout Engine database object (plan §3.5), so Layout
Engine's generated commands work on it: `get_sta_<type>s` (name patterns, `-of`,
`-filter`), `get_properties` (with chained paths such as `.points.pin`),
`report_properties`, and, where a class allows them, `create_sta_<type>`,
`update_sta_<type>` and `delete_sta_<type>`. Each pull request that adds or
changes a class or field updates its entry here.

Times, capacitances and other physical values read and filter in the session's
user units (`report_units`, `set_user_units`); they are stored in SI.

## What is saved

| Kind | Saved by `write_db` | Undo | Classes |
|---|---|---|---|
| Inputs | yes | yes | `StaAnalysis`, `StaMode` and the constraint classes, `StaCorner`, `StaSupplyVoltage`, `StaScenario` |
| Imported data | no: read again with `sta_read_liberty` | no | the library classes below |
| Results | no: recomputed by `sta_update_timing` | no | (none yet) |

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
| `top` | Design | The design being timed (`sta_link -top`); empty means the current Layout's design, else the current Schematic's |
| every option | | One field per option in `COMMANDS.md` (`sta_set_option`), with the same name, default and range. Choices read in upper case (`NLDM`, `SAME_TRANSITION`); `sta_set_option` takes any case. `crpr_refine_threshold` is a time. |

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
| `process` | double | Process factor; unset: 1 |
| `voltage` | voltage | Nominal voltage; unset: the libraries' own |
| `temperature` | double | Celsius; unset: 25 |
| `rc_corner_early`, `rc_corner_late` | string | The core `RcCorner`s it reads parasitics from, by name (STA-041); unset: the only one, and early for late |
| `supply_voltages` | StaSupplyVoltage list | Its per-supply voltages |

A corner's process, voltage and supply voltages can't be negative (`STA-SCN-002`); one
a scenario uses can't be deleted (`STA-SCN-003`).

### StaSupplyVoltage

A corner's voltage for one supply net: `name` (the supply net, unique in the corner:
`sta_supply_voltage:CORNER/NAME`) and `voltage`.

### StaScenario

| Field | Type | |
|---|---|---|
| `name` | string | Its name (`sta_scenario:NAME`) |
| `mode`, `corner` | StaMode, StaCorner | What it times, and where; both must exist (`STA-SCN-001`) |
| `setup`, `hold`, `drv` | `ON`, `OFF` | Its analyses: setup (max), hold (min), design-rule checks; unset (left out): on |
| `si`, `noise` | bool | Crosstalk delay and glitch analysis; off by default |
| `active` | `ON`, `OFF` | Whether `sta_update_timing` times it; unset (left out): on. `sta_set_active_scenarios` sets them all |

`current_sta_scenario`, the scenario computed properties read (STA-090), waits for
Layout Engine (plan §5.5).

Layout Engine's generated `create_` commands don't apply a field's default yet: an
omitted bool is false and an omitted number required. So the corner's PVT fields are
optional (empty until set) and the switches that default to on are optional `ON`/`OFF`
enums, empty meaning on.

## Modes and constraints

### StaMode

A timing mode: one SDC setup. `sta_read_sdc` and `sta_sdc_eval` make the mode
they name (`default` without `-mode`); the general SDC commands set its fields.
Saved, undoable. There's no `create_sta_mode` yet: Layout Engine's generated creates
don't apply defaults, so it would need every unit. `current_sta_mode` waits for Layout
Engine too (plan §5.5). A scenario's mode can't be deleted
(`STA-SCN-003`). Each constraint class (STA-032…035) is a child list of it.

| Commands | |
|---|---|
| `get_sta_modes` | Every mode |
| `update_sta_mode sta_mode:NAME -<field> value` | Changes a field, with STA's checks (`STA-SDC-012`, `-013`) |
| `delete_sta_mode sta_mode:NAME` | Deletes it and its constraints |

| Field | Type | |
|---|---|---|
| `name` | string | Its name |
| `power_state` | string | The UPF power state it's analysed in (STA-131); empty for none |
| `sdc_files` | string list | The SDC files read into it, in order |
| `sdc_version` | string | The last file's `sdc_version` (2.2 when not set) |
| `time_unit`, `capacitance_unit`, `resistance_unit`, `voltage_unit`, `current_unit`, `power_unit` | double | SI value of one unit of its SDC numbers (`set_units`): 1e-9, 1e-12, 1e3, 1, 1e-3, 1e-3 by default |
| `hierarchy_separator` | string | `set_hierarchy_separator`; `/` by default |
| `current_design` | Design | `current_design`; unset until given |
| `current_instance` | string | `current_instance`, the instance names are relative to; empty for the top |
| `last_sequence` | int | The sequence number of its newest constraint |

Every constraint class has `mode` (its StaMode), `source` (`file:line` of the
command that made it) and `sequence` (its order in the mode), and no generated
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
| `StaException` | `kind` (`StaExceptionKind`: FALSE_PATH, MULTICYCLE, MAX_DELAY, MIN_DELAY, GROUP_PATH), `setup_hold`, `rf`, `start`, `end`, `multiplier`, `value` (time), `ignore_clock_latency`, `probe`, `reset_path`, `comment`, `group`, `default_group`; child list `points` |
| `StaExceptionPoint` (child of `StaException`) | `role` (`StaPointRole`: FROM, THROUGH, TO), `through_index` (order among the throughs, from 0), `rf`, `clocks`, `pins`, `ports`, `cells`, `nets`, `objects`. `get_properties $e .points.pins` lists an exception's pins |
| `StaPathGroup` | `name` (unique in its mode), `weight`, `critical_range` |
| `StaOperatingConditions` (`get_sta_operating_conditions`) | `condition`, `max_condition`, `min_condition`, `library`, `max_library`, `min_library`, `analysis_type` (`StaAnalysisType`: NONE, SINGLE, BC_WC, ON_CHIP_VARIATION), `cells` |
| `StaWireLoadSetting` | `kind` (`StaWireLoadKind`: MODEL, MODE, MIN_BLOCK_SIZE, SELECTION_GROUP), `name`, `library`, `min_max`, `wire_load_mode` (`StaWireLoadMode`: TOP, ENCLOSED, SEGMENTED), `block_size`, `cells`, `ports` |
| `StaVoltage` | `supplies` (names), `value`, `min_value` (optional) |
| `StaVoltageArea` | `name` (unique in its mode), `coordinates` (microns), `guard_band_x`, `guard_band_y`, `cells` |
| `StaLevelShifterRule` | `rule` (`StaLevelShifterRuleKind`: ALL, LOW_TO_HIGH, HIGH_TO_LOW), `threshold_voltage`, `threshold_percent`; one per mode |
| `StaDesignLimit` | `kind` (`StaDesignLimitKind`: MAX_DYNAMIC_POWER, MAX_LEAKAGE_POWER, MAX_AREA), `value` (watts, or library area units) |
| `StaDerate` | `value`, `early_late`, `rf`, `cell_delay`, `net_delay`, `cell_check`, `clock`, `data`, `static_delay`, `dynamic_delay`, `increment`, `min_period`, `min_pulse_width`, `aocvm_guardband`, `pocvm_guardband`, `pocvm_coefficient_scale_factor`, `pocvm_subtract_sigma_factor_from_nominal` |

## Libraries

Made by `sta_read_liberty` (`COMMANDS.md`). Session-only and not undoable: they
are read again in each session, and `undo` skips them. There are no
`create_`, `update_` or `delete_` commands for them, except
`delete_sta_library`, which deletes a library and everything in it. Values are
SI. Fields of type time and capacitance read in user units; plain numbers
(table indexes and values, units) read in SI.

| Class | Token | Parent | Children |
|---|---|---|---|
| `StaLibrary` | `sta_library:NAME` | | `cells`, `voltages`, `operating_conditions`, `wire_loads`, `wire_load_selections`, `driver_waveforms`, `ocv_derates` |
| `StaLibVoltage` | `sta_lib_voltage:LIB/NAME` | StaLibrary | |
| `StaLibCell` | `sta_lib_cell:LIB/CELL` | StaLibrary | `pins`, `pin_groups`, `pg_pins`, `arcs`, `sequentials`, `modes`, `ocv_derates` |
| `StaLibPin` | `sta_lib_pin:LIB/CELL/PIN` | StaLibCell | `tables`, `ccsn_stages` |
| `StaLibPinGroup` | `sta_lib_pin_group:LIB/CELL/NAME` | StaLibCell | |
| `StaLibPgPin` | `sta_lib_pg_pin:LIB/CELL/NAME` | StaLibCell | |
| `StaLibArc` | `sta_lib_arc:<N>` | StaLibCell | `tables`, `ccsn_stages` |
| `StaLibTable` | `sta_lib_table:<N>` | StaLibArc, StaLibPin, StaLibrary, StaLibOcvDerate or StaLibCcsnStage (one of them) | |
| `StaLibCcsnStage` | `sta_lib_ccsn_stage:<N>` | StaLibPin or StaLibArc (one of them) | `tables` |
| `StaLibOcvDerate` | `sta_lib_ocv_derate:<N>` | StaLibrary or StaLibCell (one of them) | `tables` |
| `StaLibSequential` | `sta_lib_sequential:LIB/CELL/NAME` | StaLibCell | |
| `StaLibMode` | `sta_lib_mode:LIB/CELL/NAME` | StaLibCell | |
| `StaLibOperatingConditions` | `sta_lib_operating_conditions:LIB/NAME` | StaLibrary | |
| `StaWireLoad` | `sta_wire_load:LIB/NAME` | StaLibrary | |
| `StaWireLoadSelection` | `sta_wire_load_selection:LIB/NAME` | StaLibrary | |

For example:

```tcl
sta_read_liberty slow.lib
get_sta_lib_cells -of sta_library:slow -filter {.area > 2}
get_properties [get_sta_lib_cells sta_library:slow INV_X1] .arcs.tables.values
get_sta_lib_pins -of sta_lib_cell:slow/INV_X1 -filter {.direction == INPUT}
get_sta_lib_cells -of sta_library:slow -filter {.register_class == FLIP_FLOP}
get_properties sta_lib_cell:slow/DFFR_X1 .sequentials.next_state
```

### StaLibrary

| Field | Type | |
|---|---|---|
| `name`, `file`, `delay_model` | string | The library group's name, the file read, `delay_model` |
| `time_unit`, `capacitance_unit`, `voltage_unit`, `current_unit`, `resistance_unit`, `power_unit` | time, capacitance, … | The library's units, read in user units (`1` for a `1ns` library when user time is ns); Liberty's defaults (ns, pF, V, mA, kohm, nW) when not given |
| `distance_unit` | number | The library's distance unit in metres (`1e-6` for `1um`, the default) |
| `nom_process`, `nom_temperature` | number | Nominal process and temperature (°C) |
| `nom_voltage` | voltage | Nominal voltage |
| `input_threshold_pct_rise` … `slew_upper_threshold_pct_fall` | number | The eight delay and slew thresholds (%); 50 and 20/80 when not given |
| `slew_derate_from_library` | number | 1 when not given |
| `default_max_transition` | time | Empty when not given |
| `default_max_capacitance`, `default_input_pin_cap`, `default_output_pin_cap`, `default_inout_pin_cap` | capacitance | Empty when not given |
| `default_max_fanout`, `default_fanout_load` | number | Empty when not given |
| `default_wire_load`, `default_wire_load_mode`, `default_wire_load_selection`, `default_operating_conditions` | string | |
| `k_factor_names`, `k_factor_values` | lists | Every `k_*` attribute, in file order, and its value (stored, applied only with `liberty_k_factor_scaling`) |
| `unsupported_attributes`, `unsupported_counts` | lists | Each group or attribute STA doesn't model, as `parent/name` (`cell/test_cell`, `pin/driver_type`), and how often it was seen. Power groups (`internal_power`, `leakage_power`) are dropped, not counted |
| `default_ocv_derate_group`, `default_ocv_derate_distance_group` | string | The `ocv_derate` groups of cells that name none (AOCV, and the distance derate of LVF sigma) |
| `ocv_arc_depth` | number | Each arc's AOCV depth unless its cell or timing group gives one; 1 when not given |
| `skipped` | list | Kinds of data left out when it was read: `ccs` when read with CCS skipped (no output current, receiver capacitance or driver waveforms), `noise` when read with noise skipped (no CCS noise stages, noise immunity, propagated noise, steady-state current or resistance, hyperbolic noise or CCB references) |

Templates (`lu_table_template` and the like) aren't objects: each table holds
its own variables and indexes.

### StaLibCell

| Field | Type | |
|---|---|---|
| `name` | string | |
| `area` | number | |
| `dont_use`, `dont_touch`, `is_macro`, `is_pad` | bool | `dont_use`, `dont_touch`, `is_macro_cell`, `pad_cell` |
| `footprint` | string | `cell_footprint` |
| `register_class` | `NONE`, `FLIP_FLOP`, `MASTER_SLAVE`, `LATCH`, `FLIP_FLOP_BANK`, `LATCH_BANK`, `STATETABLE` | From its first `ff`, `latch`, `ff_bank` or `latch_bank` group (`MASTER_SLAVE` when the ff has `clocked_on_also`); `STATETABLE` when it has only a statetable |
| `clock_gating` | string | `clock_gating_integrated_cell` (`latch_posedge`, …); empty when not a clock gate |
| `ocv_derate_group`, `ocv_derate_distance_group` | string | The `ocv_derate` groups it uses: one of its own `ocv_derates`, else the library's; empty for the library's default |
| `ocv_arc_depth` | number | Its arcs' AOCV depth unless a timing group gives one; empty when not given |
| `is_level_shifter`, `level_shifter_type` | bool, `NONE`/`LH`/`HL`/`HL_LH` | |
| `input_voltage_range`, `output_voltage_range` | lists of voltages | Lower and upper bound; empty when not given |
| `is_isolation_cell`, `is_clock_isolation_cell`, `always_on` | bool | |
| `switch_cell_type` | `NONE`, `COARSE_GRAIN`, `FINE_GRAIN` | |
| `retention_cell` | string | Its retention style; empty when not a retention cell |

### StaLibVoltage

A `voltage_map` entry.

| Field | Type | |
|---|---|---|
| `name` | string | The supply's name |
| `voltage` | voltage | |

### StaLibPin

A pin, or one bit of a bus (named `D[3]`).

| Field | Type | |
|---|---|---|
| `name` | string | |
| `direction` | `INPUT`, `OUTPUT`, `INOUT`, `INTERNAL` | `INPUT` when not given |
| `bus`, `bit` | string, integer | The bus or bundle it belongs to, and its bit (`-1` when not a bus bit) |
| `capacitance`, `rise_capacitance`, `fall_capacitance` | capacitance | `capacitance` defaults to the library's default for its direction; rise and fall default to it |
| `rise_capacitance_min`/`_max`, `fall_capacitance_min`/`_max` | capacitance | `rise_capacitance_range`, `fall_capacitance_range`; empty when not given |
| `max_capacitance`, `min_capacitance` | capacitance | Empty when not given |
| `max_transition`, `min_transition`, `min_pulse_width_high`, `min_pulse_width_low`, `min_period` | time | Empty when not given |
| `max_fanout`, `min_fanout`, `fanout_load` | number | Empty when not given |
| `function`, `three_state`, `state_function`, `power_down_function` | string | Boolean expressions, as written; on a bus bit, a bus, bundle or bank of the same width named in it is replaced by its bit, and the expression is stored in canonical form (`IQ` on bus `Q[2]` becomes `IQ[2]`) |
| `internal_node` | string | As written |
| `register_clock`, `register_data`, `register_clear`, `register_preset` | bool | Whether a register's `clocked_on`/`clocked_on_also`/`enable`/`enable_also`, `next_state`/`data_in`, `clear` or `preset` names it |
| `state_variable`, `state_inverted` | string, bool | When its function is just a state variable or internal node (`IQ`, `!IQN`): that name, and whether it is inverted |
| `clock_gate_role` | `NONE`, `CLOCK`, `ENABLE`, `TEST`, `OBSERVE`, `OUTPUT` | Its `clock_gate_*_pin` attribute |
| `is_clock` | bool | `clock : true` |
| `related_power_pin`, `related_ground_pin` | string | As written; each must name a pg_pin of the cell |
| `power_pin`, `ground_pin` | StaLibPgPin | Its rails: the pg_pin `related_power_pin` (`related_ground_pin`) names, else the cell's only `PRIMARY_POWER` (`PRIMARY_GROUND`) pg_pin; empty when there is none or more than one |
| `related_bias_pins` | list of strings | `related_bias_pin`: well pg_pins of the cell |
| `input_signal_level`, `output_signal_level` | string | `voltage_map` names |
| `input_signal_level_high`/`_low`, `output_signal_level_high`/`_low` | voltage | Empty when not given |
| `level_shifter_data_pin`, `level_shifter_enable_pin`, `isolation_cell_data_pin`, `isolation_cell_enable_pin`, `clock_isolation_cell_clock_pin`, `switch_pin`, `always_on` | bool | |
| `isolation_enable_condition`, `switch_function`, `pg_function` | string | Boolean expressions (`pg_function` may name pg_pins) |
| `retention_pin_class`, `retention_disable_value` | `NONE`/`SAVE`/`RESTORE`/`SAVE_RESTORE`, integer | `retention_pin (class, value)`; the value is empty when not given |
| `driver_waveform`, `driver_waveform_rise`, `driver_waveform_fall` | string | The `driver_waveform_name` of the library's `normalized_driver_waveform` used for this pin (both edges, rising, falling); empty for the library's default |

| `hyperbolic_noise_high`, `hyperbolic_noise_low`, `hyperbolic_noise_above_high`, `hyperbolic_noise_below_low` | lists of numbers | A `hyperbolic_noise_*` group's `height_coefficient` (V), `area_coefficient` (V·s) and `width_coefficient` (s), SI; empty when not given |

Its `tables` are the receiver capacitance tables of its `receiver_capacitance`
groups (CCS), each with that group's `when`. Its `ccsn_stages` are its
`ccsn_first_stage` (input and inout pins), `ccsn_last_stage` (output and inout
pins), `input_ccb` and `output_ccb` groups.

### StaLibPinGroup

A bus or bundle. Its bits or members are `StaLibPin`s of the same cell.

| Field | Type | |
|---|---|---|
| `name` | string | |
| `kind` | `BUS`, `BUNDLE` | |
| `bus_type`, `bit_from`, `bit_to` | string, integers | A bus's type and the bit range it gives |
| `direction` | as StaLibPin | |
| `members` | list of strings | Its pins' names, in order (`D[3] D[2] D[1] D[0]` for `bit_from : 3; bit_to : 0`) |

### StaLibPgPin

| Field | Type | |
|---|---|---|
| `name`, `voltage_name`, `user_pg_type`, `physical_connection` | string | As written; `voltage_name` must be in the library's `voltage_map` |
| `pg_type` | `NONE`, `PRIMARY_POWER`, `PRIMARY_GROUND`, `BACKUP_POWER`, `BACKUP_GROUND`, `INTERNAL_POWER`, `INTERNAL_GROUND`, `PWELL`, `NWELL`, `DEEPPWELL`, `DEEPNWELL` | `NONE` when not given |
| `voltage` | voltage | `voltage_name`'s voltage; empty when not given |
| `direction` | as StaLibPin | `INPUT` when not given (a switch's controlled pg_pin is `OUTPUT`) |
| `std_cell_main_rail`, `permit_power_down` | bool | |
| `related_bias_pins` | list of strings | `related_bias_pin`: well pg_pins of the cell |
| `switch_function`, `pg_function` | string | Boolean expressions |

### StaLibArc

One related pin to one pin of a timing group: a group with `related_pin : "A B"`
in a bus of four bits makes eight arcs.

| Field | Type | |
|---|---|---|
| `from_pin` | StaLibPin | The related pin; empty for `min_pulse_width` and `minimum_period` arcs without one |
| `to_pin` | StaLibPin | The pin the timing group is in |
| `related_output_pin` | StaLibPin | For multi-output cells; empty when not given |
| `timing_type` | `COMBINATIONAL` … `RETAINING_FALL` | Every Liberty `timing_type`; `COMBINATIONAL` when not given |
| `timing_sense` | `NONE`, `POSITIVE_UNATE`, `NEGATIVE_UNATE`, `NON_UNATE` | As given; when a combinational arc leaves it out, inferred from the pin's function in the related pin, under the arc's `when` (and through a latch's `data_in` when the function is the latch's state). `NONE` when neither gives one |
| `timing_sense_inferred` | bool | Whether `timing_sense` was inferred |
| `when`, `sdf_cond` | string | As written |
| `mode_name`, `mode_value` | string | `mode (name, value)` |
| `ocv_arc_depth` | number | The timing group's `ocv_arc_depth`; empty when not given (the cell's, else the library's applies) |
| `steady_state_resistance_high`, `_low`, `_above_high`, `_below_low` | resistance | Empty when not given |
| `tied_off` | bool | `tied_off : true`: the timing group only holds a tied-off output's I-V curves and steady-state resistance (no related pin) |
| `active_input_ccbs`, `active_output_ccbs`, `propagating_ccbs` | lists of strings | `active_input_ccb`, `active_output_ccb` and `propagating_ccb`: names of the cell's `input_ccb` and `output_ccb` groups (`propagating_ccbs` is the related pin's input CCB, then the output CCB) |

Its `ccsn_stages` are its timing group's `ccsn_first_stage` and
`ccsn_last_stage` groups. Its noise tables are among its `tables`: noise
immunity (by `INPUT_NOISE_WIDTH` and `TOTAL_OUTPUT_NET_CAPACITANCE`, in volts),
legacy propagated noise height (volts) and width (seconds) (by
`INPUT_NOISE_WIDTH`, `INPUT_NOISE_HEIGHT` and `TOTAL_OUTPUT_NET_CAPACITANCE`),
and steady-state current (by `IV_OUTPUT_VOLTAGE`, in amperes). Polynomial
forms (`orders`, `coefs`) are counted as unsupported and left out.

### StaLibTable

| Field | Type | |
|---|---|---|
| `arc`, `pin`, `library`, `ocv_derate`, `ccsn_stage` | references | Its parent: an arc's timing or noise table, a pin's receiver capacitance, a library's driver waveform, an `ocv_derate` group's factors, or a CCS noise stage's table; the others are empty |
| `kind` | `CELL_RISE`, `CELL_FALL`, `RISE_TRANSITION`, `FALL_TRANSITION`, `RISE_CONSTRAINT`, `FALL_CONSTRAINT`, `RISE_PROPAGATION`, `FALL_PROPAGATION`, `RETAINING_RISE`, `RETAINING_FALL`, `RETAIN_RISE_SLEW`, `RETAIN_FALL_SLEW`, `OUTPUT_CURRENT_RISE`, `OUTPUT_CURRENT_FALL`, `RECEIVER_CAPACITANCE1_RISE`, `RECEIVER_CAPACITANCE1_FALL`, `RECEIVER_CAPACITANCE2_RISE`, `RECEIVER_CAPACITANCE2_FALL`, `NORMALIZED_DRIVER_WAVEFORM`, `OCV_DERATE_FACTORS`, `DC_CURRENT`, `OUTPUT_VOLTAGE_RISE`/`_FALL`, `PROPAGATED_NOISE_HIGH`/`_LOW`, `NOISE_IMMUNITY_HIGH`/`_LOW`/`_ABOVE_HIGH`/`_BELOW_LOW`, `PROPAGATED_NOISE_HEIGHT_*` and `PROPAGATED_NOISE_WIDTH_*` (same four regions), `STEADY_STATE_CURRENT_HIGH`/`_LOW`/`_TRISTATE` | The table group; an LVF group has its base kind (`ocv_sigma_cell_rise` is `CELL_RISE`) |
| `statistic` | `NOMINAL`, `SIGMA`, `MEAN_SHIFT`, `STD_DEV`, `SKEWNESS` | `NOMINAL`, or the LVF group (`ocv_sigma_*`, `ocv_mean_shift_*`, `ocv_std_dev_*`, `ocv_skewness_*`); all are in seconds, skewness being the cube root of the third central moment |
| `sigma_type` | `EARLY_AND_LATE`, `EARLY`, `LATE` | An LVF table's `sigma_type` (`EARLY_AND_LATE` when not given; ignored on constraint tables) |
| `rf_type`, `derate_type`, `path_type` | `RISE_AND_FALL`/`RISE`/`FALL`, `EARLY`/`LATE`, `CLOCK_AND_DATA`/`CLOCK`/`DATA` | An `ocv_derate_factors` table's attributes |
| `template_name` | string | Its template; `scalar` for a single value |
| `variable_1`, `variable_2`, `variable_3` | `INPUT_NET_TRANSITION`, `TOTAL_OUTPUT_NET_CAPACITANCE`, … | Each index's variable, in the template's order; `NONE` past the last |
| `index_1`, `index_2`, `index_3` | lists of numbers | SI (seconds, farads, volts, metres); a table's own `index_*` replaces its template's |
| `values` | list of numbers | SI, row-major: `values[(i * n2 + j) * n3 + k]` is at `index_1[i]`, `index_2[j]`, `index_3[k]`; seconds, except farads for receiver capacitance, amperes for `DC_CURRENT` and steady-state current, volts for noise immunity and propagated noise height, and no unit for AOCV factors |
| `name` | string | A driver waveform's `driver_waveform_name`; empty for the library's default |
| `when` | string | A pin receiver capacitance table's group's `when` |
| `reference_times`, `vector_offsets`, `times`, `currents`, `voltages` | lists | Vector tables only; see below |

Equal arrays are stored once and shared between tables.

**CCS output current** (`OUTPUT_CURRENT_RISE`, `OUTPUT_CURRENT_FALL`): the
table's `vector` groups are packed. `index_1` and `index_2` are the grid every
vector's single input transition and load values make (sorted, SI),
`variable_1` and `variable_2` their variables and `variable_3` `TIME`; `values`
and `index_3` are empty. Grid point `p = i * n2 + j` has its `reference_time`
at `reference_times[p]`, and its times and currents at
`times[vector_offsets[p] .. vector_offsets[p + 1]]` and the same range of
`currents`. A point no vector gives has an empty range. Times are absolute, in
the session's time unit in Tcl (seconds in C++), currents in its current unit
(amperes), positive into the output for a rising one.

**CCS noise vectors** (`OUTPUT_VOLTAGE_RISE`/`_FALL`, `PROPAGATED_NOISE_HIGH`/
`_LOW`) are packed the same way into `voltages` (volts) instead of `currents`.
An output voltage table's grid is input transition by load (`variable_3`
`TIME`); a propagated noise table's is noise height by noise width by load
(`index_1` to `index_3`; its times are the vectors' `index_4`), with grid point
`p = (i * n2 + j) * n3 + k`. `reference_times` is empty unless a vector gives
one.

### StaLibCcsnStage

A CCS noise stage: a `ccsn_first_stage` or `ccsn_last_stage` group of a pin or
a timing group, or a pin's named `input_ccb` or `output_ccb` group. Its
`tables` are its `dc_current` (`DC_CURRENT`, by `INPUT_VOLTAGE` and
`OUTPUT_VOLTAGE`, in amperes), `output_voltage_rise`/`_fall` and
`propagated_noise_high`/`_low` groups.

| Field | Type | |
|---|---|---|
| `pin`, `arc` | references | Its parent; the other is empty |
| `kind` | `FIRST_STAGE`, `LAST_STAGE`, `INPUT_CCB`, `OUTPUT_CCB` | The group |
| `name` | string | An `input_ccb`'s or `output_ccb`'s name; empty for the others |
| `is_needed`, `is_inverting`, `is_pass_gate` | bool | `is_needed` is true when not given; `is_inverting` is required when it is |
| `stage_type` | `NONE`, `PULL_UP`, `PULL_DOWN`, `BOTH` | `NONE` when not given |
| `miller_cap_rise`, `miller_cap_fall` | capacitance | Empty when not given |
| `related_ccb_node`, `when`, `signal_level` | string | As written (`signal_level` is `input_signal_level` or `output_signal_level`) |
| `mode_name`, `mode_value` | string | `mode (name, value)` |

### StaLibOcvDerate

An `ocv_derate` group: AOCV derate factors by `path_depth` and `path_distance`
(each `ocv_derate_factors` a `StaLibTable` of kind `OCV_DERATE_FACTORS`, values
without unit, distances in metres). Under the library, or under a cell for a
group that applies to that cell only. A later group of the same name in the
same place replaces the earlier one.

| Field | Type | |
|---|---|---|
| `name` | string | |

### StaLibSequential

An `ff`, `latch` or `statetable` group. An `ff_bank` or `latch_bank` of N bits
gives N of them, one per bit, named and written per bit.

| Field | Type | |
|---|---|---|
| `name` | string | `variable_1` (`IQ`, `IQ[2]` for a bank bit), or a statetable's first internal node |
| `kind` | `FF`, `LATCH`, `FF_BANK`, `LATCH_BANK`, `STATETABLE` | The group |
| `variable_1`, `variable_2` | string | The state variables (`IQ`, `IQN`; `IQ[2]`, `IQN[2]` for bit 2 of a bank) |
| `bank`, `bit`, `bits` | string, integers | A bank bit's bank (as written), bit, and the bank's width; empty, `-1` and `1` otherwise |
| `clocked_on`, `clocked_on_also`, `next_state`, `enable`, `enable_also`, `data_in`, `clear`, `preset` | string | Boolean expressions; in a bank bit, a bus, bundle or bank of the bank's width is replaced by its bit |
| `clear_preset_var1`, `clear_preset_var2` | string | `L`, `H`, `N`, `T` or `X` |
| `input_nodes`, `internal_nodes` | lists of strings | A statetable's nodes |
| `table` | list of strings | A statetable's rows, `inputs : current : next`, one string each |

### StaLibMode

A `mode_definition` group; arcs name it in `mode_name`.

| Field | Type | |
|---|---|---|
| `name` | string | |
| `values`, `whens`, `sdf_conds` | lists of strings | Each `mode_value`, its `when` and its `sdf_cond`, in the same order |

### StaLibOperatingConditions

| Field | Type | |
|---|---|---|
| `name`, `tree_type` | string | |
| `process`, `temperature` | number | |
| `voltage` | voltage | |

### StaWireLoad

| Field | Type | |
|---|---|---|
| `name` | string | |
| `resistance`, `capacitance`, `area`, `slope` | number | Per unit length, in the library's units |
| `fanouts`, `lengths` | lists | `fanout_length (fanout, length)` pairs, in order |

### StaWireLoadSelection

| Field | Type | |
|---|---|---|
| `name` | string | |
| `min_areas`, `max_areas`, `wire_loads` | lists | `wire_load_from_area (min, max, wire_load)` rows, in order |

