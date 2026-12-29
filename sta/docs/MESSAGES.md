# sta messages

Every diagnostic STA prints has an id `STA-<AREA>-<nnn>` and a severity, and is
listed here with what it means and what to do about it (plan §4.5). Each pull request
that adds a message adds its entry.

| Area | Component |
|---|---|
| `LNK` | Linking the netlist |
| `GRF` | Timing graph |
| `SDC` | SDC constraints |
| `UPF` | UPF power intent |
| `PAR` | Parasitics |
| `DLY` | Delay calculation |
| `SRC` | Search: clocks, arrivals, checks |
| `VAR` | Variation: derates, AOCV, POCV/LVF |
| `SI` | Crosstalk and glitch |
| `INC` | Incremental updates |
| `RPT` | Reports |
| `SPC` | SPICE correlation |
| `API` | C++ API |

Lines are printed as `[STA-SDC-012] Warning: text`, or with a source as
`top.sdc:7: [STA-SDC-012] Warning: text`. Reading Liberty files reports the
liberty extension's `LIB-<nnn>` messages
([its `MESSAGES.md`](https://github.com/SynthoSilicon/liberty/blob/main/docs/MESSAGES.md)).

## API: general

| Id | Severity | Meaning | What to do |
|---|---|---|---|
| `STA-API-001` | error | A unit (such as `1ns`, `1pf`, `1kohm`) isn't one of the quantity's units. | Use an SI prefix (`f p n u m k M`) and the quantity's symbol (`s`, `F`, `ohm`, `V`, `A`, `W`). |
| `STA-API-002` | error | A `-regexp` pattern isn't a valid regular expression, or has thousands of characters in a row or parentheses in each other. | Fix the pattern (ECMAScript syntax; it must match the whole name). |
| `STA-API-003` | error | A Tcl list is malformed: an unmatched brace or quote, or text right after a closing brace or quote. | Fix the quoting of the list. |
| `STA-API-004` | error | `sta_set_option` was given an option it doesn't have. | Use one of the options listed in `COMMANDS.md` (`report_properties sta_analysis:sta` shows them once one is set). |
| `STA-API-005` | error | An option's value is of the wrong kind or out of its range, from `sta_set_option` or `update_sta_analysis`. | Give a value of the kind and range listed in `COMMANDS.md`. |
| `STA-API-006` | error | C++ only: `sta::Timing::of` in a program that the sta extension isn't built into. | Add `sta` to the project's extensions. |
| `STA-API-007` | error | C++ only: `estimate_resize` was given timing results that are out of date, or that don't have the scenario. | Call `update()` and use the results it gives. |
| `STA-API-008` | error | C++ only: `estimate_resize` can't say what that cell would do: the pin is a port, the cell is in a clock's network, the scenario's libraries don't have the other cell, or that one has other pins, functions or arcs. | Give a pin of a data cell or register, and another size of its cell. |

## LNK: Linking

| Id | Severity | When | What to do |
|---|---|---|---|
| `STA-LNK-001` | error | `sta_bind` has no design: no `-top` and no current Layout or Schematic, a `-top` that isn't a design, or a design with no Schematic. | Read the Verilog netlist (`read_verilog -netlist`), make a Layout or Schematic current, or give `-top`. |
| `STA-LNK-002` | error | Instances with no design (placeholders; up to ten are named). | Read the missing modules or Liberty cells, or link with `-allow_black_boxes`. |
| `STA-LNK-003` | warning | An instance whose design is neither a Liberty cell nor a netlist with instances: a black box, whose pins get no timing arcs. | Read the library that has the cell, or the module's netlist. |
| `STA-LNK-004` | warning | A leaf's input pin is unconnected. | Connect it, or set a case constant once SDC is supported. |
| `STA-LNK-005` | error | A net has several drivers and they aren't all three-state outputs. The link still succeeds. | Fix the netlist. |
| `STA-LNK-006` | warning | A net has loads and no driver (and no bidirectional or unknown-direction pin). | Drive it, or constrain it as an input. |
| `STA-LNK-007` | warning | An instance has a database pin its Liberty cell has neither as a signal pin nor as a `pg_pin`. | Check that the netlist and the library match. |
| `STA-LNK-008` | warning | A hierarchical instance has a pin with no port of the same name in its design: that connection is dropped. | Fix the netlist. |
| `STA-LNK-009` | error | A design is instantiated inside itself. | Fix the netlist. |
| `STA-LNK-010` | info | `sta_bind`'s summary: leaf instances, black boxes, hierarchical instances, pins, ports and nets. | None. |

## SDC: Constraints

| Id | Severity | When | What to do |
|---|---|---|---|
| `STA-SDC-001` | error | A command in an SDC file that isn't SDC's. It stops the file, also with `-continue_on_error`. | Remove it. `COMMANDS.md` lists SDC's commands. |
| `STA-SDC-002` | error | An option the command doesn't have. | See `COMMANDS.md` for its options. |
| `STA-SDC-003` | error | An abbreviated option that is the prefix of more than one option (they are listed). | Write more of it. |
| `STA-SDC-004` | error | An option given without its value. | Give the value. |
| `STA-SDC-005` | error | A value that isn't a number, an integer or a well-formed list. | Fix the value. |
| `STA-SDC-006` | error | A required option or argument is missing. | Give it. |
| `STA-SDC-007` | error | Options that can't be used together. | Use one of them. |
| `STA-SDC-008` | error | More arguments than the command takes. | Remove the extra ones. |
| `STA-SDC-009` | error | An option given twice that can only be given once. | Give it once. |
| `STA-SDC-010` | warning | An option newer than the file's `sdc_version`. It is still applied. | Raise `sdc_version`, or drop the option. |
| `STA-SDC-011` | warning | An `sdc_version` outside 1.1 to 2.2; the file is read as 2.2. | Fix the variable. |
| `STA-SDC-012` | error | `set_units` with a unit STA can't read, or a mode's units that aren't positive. | Use units such as `ps`, `fF`, `kohm`. |
| `STA-SDC-013` | error | A hierarchy separator other than `/ @ ^ # . \|`. | Use one of those. |
| `STA-SDC-014` | error | `current_design` names no design, or one other than the linked one. | Name the linked design, or link another (`sta_bind -top`). |
| `STA-SDC-015` | error | `current_instance` names no hierarchical instance, goes above the top, or no design is linked. | Fix the path, or `sta_bind` first. |
| `STA-SDC-016` | error | `sta_read_sdc` failed: the file and line, then the error. Nothing the file did is kept. | Fix that line, or read with `-continue_on_error`. |
| `STA-SDC-017` | warning | With `-continue_on_error`, an SDC command that failed was skipped (its error follows). | Fix it if it matters. |
| `STA-SDC-018` | error | No such mode, or a mode that can't be made or updated. | Check the mode's name. |
| `STA-SDC-019` | error | `sta_read_sdc` can't read the file. | Check the path. |
| `STA-SDC-021` | error | An object query with no linked design (netlist objects) or no library loaded (library objects). | Read a netlist and `sta_bind`, or `liberty_read`. |
| `STA-SDC-023` | error | A token that names nothing in the linked design or the loaded libraries. | Check the object; tokens come from the `get_*` commands. |
| `STA-SDC-024` | warning | A bare name matches objects of two classes; the first in the lookup order (ports, pins, cells, nets, library objects) is used. | Use a `get_*` command to say which. |
| `STA-SDC-025` | error | A bare name matches no object of the classes the argument takes. | Check the name and the current instance. |
| `STA-SDC-027` | error | An object of a class the argument doesn't take (`get_cells -of_objects` a port). | Give objects of the classes listed. |
| `STA-SDC-028` | warning | A `get_*` pattern matched nothing. | Check the pattern. |
| `STA-SDC-030` | error | A clock's period isn't positive, or its waveform has an odd number of edges, edges that don't increase, or doesn't fit in one period. | Fix `-period` or `-waveform`. |
| `STA-SDC-031` | error | A generated clock without exactly one of `-divide_by`, `-multiply_by` and `-edges`, or with `-duty_cycle` without `-multiply_by`, `-edge_shift` without `-edges` or of another length, or bad edges. | Fix the options. |
| `STA-SDC-032` | error | A generated clock without one master pin (`-source`), or with more than one `-master_clock`. | Give one `-source` pin or port. |
| `STA-SDC-033` | error | A clock without a name: a virtual clock needs `-name`, and so does a generated clock with an empty list of sources, as from a `[get_pins ...]` that found nothing. | Add `-name`, or fix the pattern. |
| `STA-SDC-034` | info or warning | A clock was redefined (same name; info), or replaced another on the same source (warning). | Use `-add` to keep both. |
| `STA-SDC-035` | error | `set_clock_latency -early` or `-late` without `-source`. | Add `-source`. |
| `STA-SDC-036` | error | `set_clock_uncertainty` with only one of `-from`/`-to`, with both objects and `-from`/`-to`, or with neither. | Use one form. |
| `STA-SDC-037` | error | `set_clock_groups` without a kind, without a non-empty group, or with `-allow_paths` not asynchronous. | Fix the options. |
| `STA-SDC-038` | error | A negative transition, pulse width or borrowing limit, a derate that isn't positive (without `-increment`), or `set_clock_jitter` without `-cycle` or `-duty_cycle`. | Fix the value. |
| `STA-SDC-039` | error | `set_sense` without a sense, with an unknown `-pulse` or `-type`, or with `-type data` and anything but `-stop_propagation`. | Fix the options. |
| `STA-SDC-040` | error | The database refused a constraint for another reason (the text says why). | Report it if unexpected. |
| `STA-SDC-041` | error | `set_input_delay`/`set_output_delay` with `-clock_fall` or `-level_sensitive` but no `-clock`, more than one `-clock`, or a `-reference_pin` that isn't a pin. | Fix the options. |
| `STA-SDC-042` | error | `set_driving_cell` without `-lib_cell`, with a cell no loaded library has, a `-pin` that isn't an output (or none given for a cell with several outputs), or a `-from_pin` with no arc to it. | Check the cell's pins (`liberty_report`). |
| `STA-SDC-043` | error | `set_disable_timing -from`/`-to` on an object that isn't a cell or library cell, or naming a pin the cell doesn't have. | Fix the pin names or objects. |
| `STA-SDC-044` | error | `set_data_check` without both a `-from` and a `-to` pin. | Give both. |
| `STA-SDC-045` | warning | An option STA records (and writes back) but doesn't apply yet. | None, or leave it out. |
| `STA-SDC-046` | error | `set_case_analysis` with a value other than 0, 1, zero, one, rising, falling. | Fix the value. |
| `STA-SDC-050` | error | A timing exception or `group_path` without any `-from`, `-through` or `-to`. | Give the paths it applies to. |
| `STA-SDC-051` | error | `group_path` without `-name` or `-default`, with both, or `-default` with `-weight`. | Fix the options. |
| `STA-SDC-052` | error | An operating condition, wire load model, selection group or library that no loaded library has. | Check the name, or read the library first. |
| `STA-SDC-053` | error | A bad value or combination for the operating-condition, wire-load, voltage-area, level-shifter or power commands (the text says which). | Fix the options. |
| `STA-SDC-054` | info | `set_min_porosity`, dropped from SDC 2.2, was ignored. | None. |
| `STA-SDC-055` | error | `sta_write_sdc` couldn't write its file. | Check the path and permissions. |
| `STA-SDC-056` | error | `create_generated_clock` without `-master_clock`, and several clocks are defined on its `-source` pin. Nothing is changed. | Choose one with `-master_clock`. |
| `STA-SDC-057` | error | `create_generated_clock` without `-add` on a source that has a generated clock from another master, or one of the masters isn't known yet. Nothing is changed. | Use `-add` with `-master_clock` to keep both, or delete the first (`delete_sta_clock`) to replace it. |
| `STA-SDC-058` | error | `set_timing_derate` with an empty list of objects, as from a `[get_cells ...]` that found nothing. Without a list it would be the whole design's derate. | Fix the pattern, or leave the objects out to derate the design. |
| `STA-SDC-059` | error | A clock, or `group_path -name`, has the name of a path group STA makes itself: `auto_async`, `auto_clock_gating` or `auto_default`. Nothing is changed. Timing stops with it too, for a design saved before STA kept these names. | Choose another name. For a clock named after its port, add `-name`. |
| `STA-SDC-060` | warning | A command replaced part of an earlier constraint, and what was to stay of it names objects that are no longer in the design (deleted, or made again by reading the netlist again). It is dropped on those. | Set it again if the objects are back. |

## SCN: Scenarios

| Id | Severity | When | What to do |
|---|---|---|---|
| `STA-SCN-001` | error | A scenario names a mode or corner that doesn't exist. | Make the mode or corner first. |
| `STA-SCN-002` | error | A corner's process or voltage, or a supply voltage, is negative. | Give a value of zero or more. |
| `STA-SCN-003` | error | Deleting a mode or corner that a scenario uses. | Delete the scenario, or point it at another mode or corner, first. |
| `STA-SCN-004` | error | A corner names a library that isn't loaded, when it is bound for timing. | Read it with `liberty_read`, or fix the corner's library names. |
| `STA-SCN-005` | error | `sta_use_scenarios`, `sta_run`, `sta_paths`, `sta_limits`, `sta_clock_pulses`, `sta_explain_delay` or another report names a scenario that doesn't exist. | Check the names with `get_sta_scenarios`. |
| `STA-SCN-006` | error | Making the default scenario, or changing a scenario's `active` flag, failed. | The message says why. |
| `STA-SCN-007` | error | A corner that doesn't exist, asked for by the engine. | Make it with `create_sta_corner`. |
| `STA-SCN-008` | error | A corner's `rc_corner`, `rc_corner_early` or `rc_corner_late` names an RC corner that doesn't exist. | Fix the name (`get_rc_corners`), or unset it to use the only RC corner. |
| `STA-SCN-009` | error | `sta_run`, `sta_paths`, `sta_limits`, `sta_clock_pulses` or `sta_audit` when no scenario is active, or for one that isn't; `sta_explain_delay` without `-scenario` when none is. | Make it active with `sta_use_scenarios`. |
| `STA-SCN-010` | error | A corner doesn't name its RC corner, for early or late analysis, and there are several, so which one to time with isn't known. The text gives the unset field and the RC corners to choose from. | Name one: `update_sta_corner sta_corner:<name> -rc_corner <rc corner>`, or `-rc_corner_early` and `-rc_corner_late` when they differ. With no corner defined yet, `create_sta_corner -name default -rc_corner <rc corner>`. |
| `STA-SCN-011` | error | A corner is given `rc_corner`, which is for both early and late analysis, with `rc_corner_early` or `rc_corner_late`. Nothing is changed. | Use one form, unsetting the other in the same command: `-rc_corner {} -rc_corner_early <a> -rc_corner_late <b>`, or `-rc_corner <a> -rc_corner_early {} -rc_corner_late {}`. |
| `STA-SCN-012` | error | A crosstalk exclusion is made or updated with no net or no neighbour. | Give both `-nets` and `-neighbours`. |
| `STA-SCN-013` | error | An overridden delay, transition or check is made or updated for something that isn't there: no cell arc, net or library check joins its two pins, a pin isn't a library cell's or its library isn't loaded, or it doesn't name one pin or port for each end. Or its value isn't a number, or a transition's is negative. | Name a cell's input and output, a net's driver and one of its loads, or a register's clock and data pins, after `liberty_read`. |
| `STA-SCN-014` | error | A cell variation's ratio isn't a fraction from 0 to 1, or its `-cells` has an empty name. Nothing is changed. | Give the standard deviation as a fraction of the delay, such as 0.05. For every cell, leave `-cells` out. |
| `STA-SCN-015` | error | A depth derate (`create_sta_depth_derate`) isn't for `EARLY` or `LATE`, has neither depths nor distances, has some that don't go up from 0, not one value for each pair of them, a value of 0 or less, an empty name in `-cells`, or `-cells` with `-kind NET`. Nothing is changed. | Correct what the message names. |
| `STA-SCN-016` | error | A voltage exception (`create_sta_voltage_exception`) names no cells, or has an empty name in `-cells`. Nothing is changed. | Give `-cells`, `-instances` or both; `-cells *` is every cell. |

## PAR: Parasitics

| Id | Severity | Meaning | What to do |
|---|---|---|---|
| `STA-PAR-001` | warning or error | A net's RC network is malformed: a node index past the node count, arrays of different lengths, or a negative or non-finite resistance, capacitance or scale. Reading the parasitics warns and ignores that net's network (Layout Engine's shape check gives the reason); a calculation on it is an error. | Fix the extractor or the SPEF file that wrote it. |
| `STA-PAR-002` | error | The moments of a net's RC network with loops didn't converge. | Report it with the network; check for resistors of wildly different sizes. |
| `STA-PAR-003` | warning | A `NetParasitics` names a net the linked design doesn't have (another design, or an occurrence that no longer exists); it is ignored. | Extract the design being timed, or link the design the parasitics are for. |

## GRF: Timing graph

| Id | Severity | When | What to do |
|---|---|---|---|
| `STA-GRF-003` | warning | A corner's libraries have no cell of a leaf's name: its arcs are disabled in that corner (once per cell). | Add the library to the corner's link libraries. |
| `STA-GRF-004` | warning | A corner's cell has no arc matching corner 0's (same from and to pins, `timing_type`, `when` and, except for checks, `timing_sense`): that edge is disabled in that corner (once per cell and arc). | Check that the corners' libraries describe the same cells. |
| `STA-GRF-005` | warning | A combinational loop (its pins, up to ten, are named) was broken by disabling one edge: the lowest-id edge entering the loop's lowest-id pin from inside it. The same netlist always breaks at the same edge. Reported once a mode is timed, unless its constants or disabled arcs break the loop. | Break it where you mean to with `set_disable_timing` (STA-033), which is respected instead. |

## DLY: Delay calculation

| Id | Severity | When | What to do |
|---|---|---|---|
| `STA-DLY-001` | warning | Table lookups went further beyond a table's axis than `table_extrapolation_warn` (a fraction of the axis span), with how many arcs and the first. The values are extrapolated linearly. | Check the slews and loads (a missing `set_load`, a huge fanout), or use libraries characterised over the range. |
| `STA-DLY-002` | info | Nets with no RC: no `NetParasitics` at the scenario's RC corner and no `set_load` on the net. They are timed with their pin loads only (plan §5.6.4). | Extract the design, read SPEF (`read_spef`), or use an RC estimation extension. |
| `STA-DLY-003` | info | A mode has wire-load settings (`set_wire_load_*`): STA doesn't use wire-load models, so they don't affect timing. Once per mode. | None; they are kept so `sta_write_sdc` writes them back. |
| `STA-DLY-005` | warning | A `set_driving_cell` case can't be used: the cell isn't in the corner's libraries, it has several outputs and no `-pin`, or no arc reaches the pin for that transition. The port is then driven ideally for that case. | Fix the cell, `-pin` or `-from_pin`. |
| `STA-DLY-006` | error | A net's RC (the message names the net and what wrote its RC) doesn't connect a driver to every pin and port on the net, or has no node for one of them, so its delays can't be worked out. The first such net is named, with how many more there are. | Extract the net again. If the RC comes from hierarchical SPEF, read every block's and the parent's file: a net crossing a block's boundary is open until both are read. |
| `STA-DLY-007` | warning | The effective capacitance of some arcs into RC nets didn't settle to 0.1 % in 10 passes; the last value is used. | See the passes with `sta_explain_delay`; check the cell's transition tables, which should rise with load. |
| `STA-DLY-008` | error | `sta_explain_delay` names something that isn't a leaf pin or top port of the linked design, or two pins no arc joins. | Name a cell's input and output pin, or a net's driver and one of its loads. |
| `STA-DLY-009` | warning | Overridden delays, transitions or checks aren't used, as nothing in the linked design is what they name any more: a cell was deleted or resized to one without the arc, or a net connected elsewhere. | Delete them (`delete_sta_delay_override` and so on), or make them for the new pins. |
| `STA-DLY-010` | warning | `delay_calc_model` is `ccs`, but some cell arcs have no output currents in their library (`output_current_rise`, `output_current_fall`), or ones that can't be used: a slew and load without a waveform, times that go back, a charge of the wrong sign. Their delay tables time them. Says how many arcs and the first. | List the cells with `sta_audit -only cell_without_currents`; load CCS libraries for them. |
| `STA-DLY-011` | info | Some libraries have output currents (CCS), and the cells that have them are timed from these. Says how many arcs are, and how many have none and are timed by their delay tables. | None needed. `sta_set_option delay_calc_model nldm` times every cell by its delay tables. |
| `STA-DLY-012` | error | A cell of the design is in two of the corner's libraries, for the same process, voltage and temperature, and only one of them has output currents (CCS) for it, or only one has variation (LVF). Libraries often come as a file for each model, and a corner can use only one of them. The message names the corner, the cell and both libraries. There are no delays and no slack. | Read only one of the files: a CCS or LVF one has the delay tables too. Or name the libraries to use: `update_sta_corner sta_corner:c -library_names {lib_ccs}`. |

## SI: Crosstalk and glitch

| Id | Severity | Meaning | What to do |
|---|---|---|---|
| `STA-SI-001` | error | The noise on a net can't be worked out: a coupling is on a node the net doesn't have or is larger than that node's whole capacitance, a receiver isn't connected to the driver, or an aggressor's transition isn't a non-negative number. | Fix the extractor or the SPEF file that wrote the net's RC. |
| `STA-SI-002` | warning | A crosstalk exclusion names a net that is gone or isn't in the linked design; that net is left out of it. | Give it the right nets with `update_sta_crosstalk_ignore`, or delete it. |
| `STA-SI-003` | warning | `sta_glitches`, or `sta_run` with glitch analysis on, in a scenario where no net has a coupling capacitance to another net of the design. An estimate's, to neighbours nobody knows, isn't used for glitches. The scenario is left out of the report, and its snapshot has no glitches of it; when that leaves `sta_glitches` no scenario, there is no report. | Read the parasitics of a routed design, with their couplings, at the scenario's RC corner. |

## SRC: Search

| Id | Severity | When | What to do |
|---|---|---|---|
| `STA-SRC-001` | error | A generated clock has no waveform: its `-master_clock` doesn't exist, no clock reaches its `-source` pin, or its master has no waveform either. Nothing is timed by it. | Define the master, or fix `-source` or `-master_clock`. |
| `STA-SRC-002` | error | Generated clocks are each other's masters (the cycle is listed). None has a waveform. | Give one of them the right `-master_clock` or `-source`. |
| `STA-SRC-003` | error | Several clocks reach a generated clock's `-source` pin and it has no `-master_clock`. It has no waveform. | Choose its master with `-master_clock`. |
| `STA-SRC-004` | warning | A generated clock's `-master_clock` doesn't reach its `-source` pin: the waveform is derived, but its source latency is 0 unless set. | Fix the `-source` pin, or set the latency with `set_clock_latency -source`. |
| `STA-SRC-005` | info | No path of cells leads from a generated clock's `-source` pin to the clock (a PLL or a black box, or `-combinational` across a register). Its source latency is its master's arrival at the `-source` pin. | Add the cell's delay with `set_clock_latency -source`, if it matters. |
| `STA-SRC-006` | warning | A generated clock's edges aren't the ones its logic makes: its rising edge is said to come from a master edge that arrives as a fall. The source latency uses the edges that do arrive. | Check `-divide_by`, `-edges` and `-invert` against the circuit. |
| `STA-SRC-007` | warning | A `set_sense` asks for a sense the clock doesn't have at that pin (such as `-negative` after a buffer); it is ignored for that clock. | Remove it, or name the clocks it is for with `-clocks`. |
| `STA-SRC-008` | error | A generated clock's options give edges that don't increase within one period (usually its `-edge_shift`). It has no waveform. | Fix the shifts or edges. |
| `STA-SRC-009` | warning | `set_clock_latency -source` on a pin or port where no clock is defined; it is ignored. | Set it on the clock or its source. |
| `STA-SRC-010` | warning | A pin or port a clock is defined on is no longer in the design. The clock starts at the ones that are left, or goes nowhere when there are none. | Define the clock again on the right pin, or delete it. |
| `STA-SRC-011` | warning | A `set_case_analysis`, `set_logic_*`, `set_disable_timing`, `set_input_delay`, `set_output_delay`, `set_clock_uncertainty`, `set_clock_gating_check`, `set_data_check`, `set_max_time_borrow`, `set_timing_derate`, `set_max_transition`, `set_max_capacitance`, `set_min_capacitance`, `set_max_fanout`, `set_min_pulse_width` or timing exception names objects that are no longer in the design (a `-clock` that isn't there leaves the data check out), or a `set_max_...`, `set_min_capacitance` or `set_min_pulse_width` a hierarchical cell or pin, or a timing exception a hierarchical pin in `-from` or `-to`, or in `-through` one that is joined to another pin of its block or whose net is driven on both sides. It counts for the ones that are left. | Set it again on the right objects, or delete it. |
| `STA-SRC-012` | warning | Case analysis or a tie cell makes the pin a clock is defined on constant: the clock doesn't start there. | Remove the case, or define the clock elsewhere. |
| `STA-SRC-013` | info | `set_input_delay` on pins where a clock is defined is ignored: the clock says when they switch. | None needed; often from `[all_inputs]`. |
| `STA-SRC-014` | error | An input or output delay's clock doesn't exist. The scenario isn't timed. | Define the clock, or set the delay again with another. |
| `STA-SRC-015` | error | An input or output delay's `-reference_pin` isn't reached by its clock or is no longer in the design, or it has no `-clock`. The scenario isn't timed. | Fix `-reference_pin` or `-clock`. |
| `STA-SRC-016` | warning | `set_sense -type data -stop_propagation` on a pin where none of the clocks it names arrives as data. It stops nothing. | Move it to the clock's way as data, or use `-type clock`. |
| `STA-SRC-017` | warning | `set_ideal_latency` on a pin that isn't on an ideal network; it is ignored. | Add `set_ideal_network`, or remove it. |
| `STA-SRC-018` | info | What `sta_run` did in a scenario: its clocks, and how many pins data arrives at. | None needed. |
| `STA-SRC-019` | error | The mode has something STA can't apply: a `set_timing_derate` with an option or object it doesn't support, or derates that add up to 0 or less ("Timing derates" in `COMMANDS.md`); `set_max_delay` or `set_min_delay` with `-probe`, or one of those two whose `-from` or `-to` names a pin where paths don't start or end. Slack that ignored it would be wrong, so none is given; arrival times are. | The message says what to name instead. For `set_min_delay` that includes a register's output in `-from`. |
| `STA-SRC-021` | warning | Two clocks' periods have no common multiple within `clock_lcm_limit` edges. They are timed by the edges nearest one launch period, which may not be the closest pair. | Usually the clocks are asynchronous: say so with `set_clock_groups`. Else give the periods more digits, or raise `clock_lcm_limit`. |
| `STA-SRC-022` | warning | What the slack leaves out: what has no clock (an output delay without one, a data check between pins that no clock's data gets to), and clock gates whose function doesn't say when they are open. | Give output delays a `-clock`, or a `set_max_delay`; the gates `set_clock_gating_check -high` or `-low`. |
| `STA-SRC-023` | warning | `set_clock_uncertainty` on a pin no clock gets to; it is ignored. | Set it on a pin of the clock's network, or on the clock. |
| `STA-SRC-025` | info | A scenario's setup and hold slack: the worst, the sum of the negative ones, and how many endpoints are violated. | None needed. |
| `STA-SRC-026` | warning | A list of worst paths misses some: at the endpoints it counts, the search passed over 10000 paths that `-distinct_routes` or `-slack_above` leaves out, or with statistical timing found 10000 more than asked for without being sure which are the worst, and stopped there. The paths listed are right. | Narrow the query with `-from`, `-through` or `-to`. |
| `STA-SRC-027` | warning | A `set_false_path`, `set_multicycle_path` or `group_path` names a pin or cell in `-from` or `-to` where no path starts or ends. That object is ignored. | Name what the message suggests. |
| `STA-SRC-028` | warning | Data going round a loop of open latches still got later after `latch_max_iterations` passes. At the latches named it counts as coming when they close, so their paths may be worse than they really are, never better. | Usually the loop is too slow: look at the setup violations in it. Else raise `latch_max_iterations`. |
| `STA-SRC-029` | warning | `set_max_time_borrow` names a cell that isn't a latch, or a pin that isn't a latch's data or enable pin. That object is ignored. A latch that a constant holds open doesn't borrow either. | Name the latch, one of those pins, or its clock. |
| `STA-SRC-030` | warning | `set_clock_gating_check` names a cell that isn't a plain cell where data gates a clock, or a pin that isn't such a cell's enable or clock pin. That object is ignored. Integrated clock-gating cells have their library's checks. | Name the gate, one of those pins, or its clock. |
| `STA-SRC-031` | error | The design changed while `sta_run` timed it, so that what it found names an object that is gone. No snapshot is made. | Run it again. |
| `STA-SRC-032` | info | A scenario's glitches, with glitch analysis on: how many receivers get a higher one than they bear, the worst slack, how many nets have coupling capacitances, and how many couldn't be checked. | None needed; `get_sta_glitches` finds the failing ones, and `sta_glitches` prints them. |
| `STA-SRC-033` | info | A scenario's checks of the clocks' pulse widths, periods and skews, after `sta_run`: for each kind the worst slack and how many pins are violated, and how many clock pins couldn't be checked. | None needed; `sta_paths` and `sta_clock_pulses` show them. |
| `STA-SRC-034` | warning | With `path_recalc worst`, so many paths of some endpoints come close to their worst that `path_recalc_limit` of them were timed again without being sure which is the worst. The paths listed are right, but another may be worse; the message says how low its slack may be. | Raise `path_recalc_limit`, or ask for fewer paths with `-from`, `-through` or `-to`. |

## UPF: Supplies and voltages

| Id | Severity | When | What to do |
|---|---|---|---|
| `STA-UPF-001` | warning | The power intent is for another design than the one timed: it isn't used, and no pin has a supply from it. | Read the timed design's UPF, or time the design the UPF is for (`sta_bind -top`). |
| `STA-UPF-002` | warning | An instance, or the top design, is an element of two power domains. The one made later has it. | Take it out of one of them. |
| `STA-UPF-003` | warning | Cells are in no power domain, so their power pins have a supply only where one is connected. The message has the first. | Give the UPF a domain for the top design (`create_power_domain -include_scope`), or name the cells in one. |
| `STA-UPF-004` | warning | `connect_supply_net -pins` names a power pin that the instance's library cell doesn't have. That connection is ignored. | Correct the name, or read the library with that cell's `pg_pin`s. |
| `STA-UPF-005` | warning | The netlist connects power pins to nets that aren't in the power intent. Each is taken as a supply of its own. | Give the net a supply net of the same name, or connect one to the port it is on (`connect_supply_net -ports`). |
| `STA-UPF-006` | warning | A power pin is connected to one supply in the power intent and to another in the netlist, or to two in the power intent. The power intent goes before the netlist, and its later command before the earlier. | Make them agree. `sta_audit -only supply_mismatch` lists each pin that the netlist has elsewhere. |
| `STA-UPF-007` | warning | Nothing says which supply a power pin connects to: a second supply of an always-on or retention cell where the domain has none or several to choose from, or a switch cell in a domain with several power switches. | Name the pin in `connect_supply_net -pins`, or the cell in the strategy's or switch's `-instance`. |
| `STA-UPF-010` | error | A mode's `power_state` names no state of the power intent, or several, or one that refers to a state that isn't there. | Give it as `TABLE.STATE` or `OBJECT.STATE`, or read the UPF first (`read_upf`). |
| `STA-UPF-011` | error | A mode's power state says two things of one supply, such as on and off. | Correct the state in the UPF, or choose another. |
| `STA-UPF-012` | warning | A voltage is given for a supply that the design doesn't have: a corner's (`create_sta_supply_voltage`) or `set_voltage -object_list`. It is ignored. | Correct the name: `sta_supplies` lists them with their other names. |
| `STA-UPF-021` | error | None of the corner's libraries has a cell at the voltages of its supplies, and it can't be interpolated between two either. The message has the cell, its voltages, those there are, and why it can't be interpolated. | Read the library for them and add it to the corner (`library_names`), or correct the voltages: `sta_voltages` shows them and what said so. To interpolate, measure the libraries (`sta_analyze_voltage_scaling`) and set `voltage_scaling` to `interpolate`. If the cell's timing doesn't matter, let it have the nearest library: `create_sta_voltage_exception`. |
| `STA-UPF-022` | error | A library of a voltage model isn't loaded, or isn't the one that was measured: its SHA-256 differs. `sta_show_voltage_models` says so of a model; `sta_set_voltage_model` refuses to make it. | Load the library that was measured, or measure this one with the command in the message. |
| `STA-UPF-023` | error | A voltage model with values that it can't have, or that don't fit together, such as margins too small for its errors; or an update of something other than its margins, or one that lowers them. Nothing is changed. | The message says which. |
| `STA-UPF-024` | error | Interpolation between libraries can't be measured: they differ in more than voltage, two have the same voltage, supplies change apart from each other, there are too few of them, a voltage of `-voltages` isn't between two of them, or interpolated values are off by as much as themselves. | Choose libraries of one process and temperature, next to each other in voltage. If only some cells differ, name the others with `-cells`. |
| `STA-UPF-025` | error | A driver never takes a load past its delay threshold, as the load's supply has too high a voltage for it. The message has the first such connection, and how many there are. | Put a level shifter there, or correct the supplies' voltages (`sta_voltages`) or the pin's supply (`sta_supplies`). A voltage exception for either cell lets timing go on. |
| `STA-UPF-025` | warning | Some tables of a library have no equal in one next to it in voltage, and weren't compared. The message has the first. | Nothing, if there are few. Such arcs can't be interpolated. |
| `STA-UPF-026` | error | There is no voltage model to write, or none with the libraries named. | Make one: `sta_analyze_voltage_scaling`. |
| `STA-UPF-027` | info, warning | The voltage model that `sta_run_spice_library_check -voltages` made; a warning when none could be, with the reason. The run is stored either way. | For the warning, see the message it has, or that the simulations gave values: `sta_show_spice_correlation`. |
| `STA-UPF-028` | warning | A corner's voltage exception has a name in `-cells` that matches no library cell in the design, or an instance that isn't in the design any more. | Correct it with `update_sta_voltage_exception`, or delete it. |

## VAR: Variation

| Id | Severity | Meaning | What to do |
|---|---|---|---|
| `STA-VAR-001` | error | `statistical_timing` is `on`, but neither the libraries nor the corner say how much any cell of the design varies. | Load libraries with LVF tables, or give the corner ratios: `create_sta_cell_variation -corner c -ratio 0.05`. Or set the option to `auto` or `off`. |
| `STA-VAR-002` | warning | Some of the design's cell arcs have no LVF table and no ratio: statistical timing takes their delays as exact. | Give the corner a ratio for those cells; 0 when they really are exact. |
| `STA-VAR-003` | warning | Names in the corner's cell variations match none of its library cells. | Correct them with `update_sta_cell_variation -cells`. |
| `STA-VAR-006` | warning | At some endpoints too many paths have different variations to follow them all, so their slack is a bound: it may be better than it says, never worse. | `sta_paths -to` such an endpoint shows the worst path it finds, with its exact slack. |
| `STA-VAR-007` | error | `aocv_enabled` is on, but neither the libraries nor the corner have a depth derate for any cell of the design. | Load libraries with `ocv_derate` groups, or give the corner tables with `create_sta_depth_derate`. Or turn the option off. |
| `STA-VAR-008` | error | `aocv_enabled` is on, and `statistical_timing` is `on`. Each allows for the same variation, so there is no slack with both. | Turn one off, or set `statistical_timing` to `auto`. |
| `STA-VAR-009` | warning | Some of the design's cells have no table by depth or distance: `set_timing_derate` counts for them, or nothing. | Give the corner a table for them. |
| `STA-VAR-010` | warning | Names in the corner's depth derates match none of its library cells. | Correct them with `update_sta_depth_derate -cells`. |
| `STA-VAR-011` | warning | A table goes by distance, and some cells on paths have no location. A path's distance is that of the cells that have one, which may be too small; where none has, it is `aocv_default_distance`. | Place the cells, or read the DEF. Before placement, set `aocv_default_distance`. |
| `STA-VAR-012` | info | Timing is statistical though nobody asked for it, as the corner's libraries have LVF tables or it has a `StaCellVariation`: slack is `statistical_sigmas` standard deviations worse than its mean. | None needed. `sta_set_option statistical_timing off` makes every delay exact. |
| `STA-VAR-013` | warning | In statistical timing, some setup, hold, recovery or removal times have no LVF table: they count as exact, so slack at those endpoints leaves their variation out. Says how many and the first. | List the cells with `sta_audit -only cell_without_variation`; load libraries with LVF tables for them, or allow for it with `set_timing_derate -cell_check`. |
| `STA-VAR-014` | info | Some cell arcs have a mean shift, standard deviation or skewness of their delay in their library (LVF moments), and statistical timing uses them. | None needed. `sta_set_option lvf_moments false` leaves them out. |
| `STA-VAR-015` | warning | The library gives some delays a skewness of 1 or more, either way. Only 0.88 of it counts at 3 `statistical_sigmas`, less at more and up to 1 at fewer, as slack can't be worked out for more (`COMMANDS.md`, "Statistical timing"). Setup, hold, recovery and removal times are limited in the same way, but not counted here. | Check the first one's `ocv_skewness` and `ocv_std_dev` tables: `ocv_skewness` is the cube root of the third moment, in time units. |

## RPT: Reports

| Id | Severity | When | What to do |
|---|---|---|---|
| `STA-RPT-001` | error | A report option has a value it can't have, or an empty list. | The message gives the values it takes. |
| `STA-RPT-003` | error | A report's option or argument names something that isn't in the timed design, that isn't of the kind it takes (paths don't start, end or pass there; no clock starts or checks data there), or a clock of a mode that isn't reported. | Check the name. For a hierarchical cell's pin, name the leaf pins or the net it connects. |
| `STA-RPT-004` | error | `-in_group` names a path group no reported scenario has. | Use a clock's name, a `group_path`'s, `auto_default`, `auto_async` or `auto_clock_gating`. |
| `STA-RPT-005` | error | A report's `-file`, or the file of `sta_write_voltage_models`, couldn't be written. | Check the path and permissions. |
| `STA-RPT-006` | error | `sta_crosstalk_nets` with no crosstalk in any scenario it is for. | Turn it on with `sta_set_option crosstalk true`, or in one scenario with `update_sta_scenario -crosstalk true`. |
| `STA-RPT-007` | error | `sta_limits` when `drv` is off in every scenario it is for. | Turn it on with `update_sta_scenario -drv true`, or name other scenarios. |
| `STA-RPT-008` | error | `sta_write_report_tables` when no snapshot is stored. | Run `sta_run` first, with `result_retention` above 0 or `-keep`. |
| `STA-RPT-009` | error | Layout Engine refused one of the tables of `sta_write_report_tables`, such as when another table has its name. No table is changed. | Delete or rename the other table. |
| `STA-RPT-010` | error | `sta_depth_derates` with the option `aocv_enabled` off. | Turn it on with `sta_set_option aocv_enabled true`. |

## SPC: SPICE correlation

| Id | Severity | When | What to do |
|---|---|---|---|
| `STA-SPC-001` | error | A SPICE setup, or one of its models, corners, supplies or pin maps, has a value that is out of range, isn't one word where a deck needs one, or repeats another of the setup. Nothing is changed. | The message says which. |
| `STA-SPC-002` | error | Deleting a corner that a SPICE setup has a `StaSpiceCorner` for. | Delete that one first. |
| `STA-SPC-003` | error | A SPICE setup without a `command` whose simulator has no default one (HSPICE, Spectre). | Give it: `update_sta_spice_setup sta_spice_setup:<name> -command {...}`, with `%deck` where the deck goes. |
| `STA-SPC-004` | error | A cell netlist, or a file it includes, can't be read or includes itself. | Fix `cell_netlists`, or the `.include` the message names. |
| `STA-SPC-005` | error | A cell netlist isn't well formed (a `.subckt` without `.ends`, `.ends` without `.subckt`, or one without a name), or has a cell twice with different ports. | Fix it at the line in the message, or leave out one of the files. |
| `STA-SPC-006` | error | A cell's `.subckt` ports aren't its Liberty pins: a port that is none of them, a pin without a port, or a port that is the node of two of the setup's supplies. | Map the pin with `create_sta_spice_pin_map`, or the supply with `create_sta_spice_supply`. |
| `STA-SPC-007` | error | A simulator's results can't be read, have no measurements, or aren't in the format of the setup's `simulator`. Or a glitch's net didn't move, so that it has no width. | Look at the simulation's log; check `simulator`, and that the command leaves the results beside the deck. |
| `STA-SPC-008` | error | A SPICE setup or corner that doesn't exist, asked for by the engine. | Make it with `create_sta_spice_setup` or `create_sta_corner`. |
| `STA-SPC-009` | error | What a cell does can't be worked out for a simulation: a function or condition that doesn't parse, a function that names something other than the cell's pins and stored values (such as a bundle), a statetable row that doesn't fit its nodes, a latch with `enable_also`, more than 20 inputs that matter to one arc, or too many stored states. | Correct the library. For the last two, constants on the cell's pins (`set_case_analysis`) leave less to go through. |
| `STA-SPC-010` | error | An arc can't be simulated or has nothing to measure: the corner's library doesn't have it or has no delay for it, it switches its output off, or no values of a cell's other pins make an arc switch, or a check end otherwise; or a path's end has no check in the library, or its data and its clock share a cell or a net just before it. Or, for crosstalk and glitches, no cell drives the net, or none that switches it. The message says whether the scenario's constants, the arc's `when` or the function is in the way. | Often nothing: a path through such an arc may be a false one. Otherwise compare the cell's `function` with its `timing` groups. |
| `STA-SPC-011` | error | The cells of a path can't be made ready to switch one after another from one source, such as a register clocked by another register's output. | Look at the path's stage decks instead, or start the path at the register's clock pin. |
| `STA-SPC-012` | error | A cell in a deck has no `.subckt` in the setup's `cell_netlists`. | Add the file that has it. For a cell that is only a load, its pin's capacitance can stand in. |
| `STA-SPC-013` | error | Nothing says what voltage a cell's supply has: neither the corner nor the library, or no cell is on a port's net. | Give it: `create_sta_supply_voltage -corner <corner> -name <supply> -voltage <volts>`. |
| `STA-SPC-014` | error | A deck, the manifest or their directory can't be written. | Check the directory, its permissions and the space left. |
| `STA-SPC-015` | error | A setup, hold, recovery or removal time wasn't found: the cell fails even with the data far from the clock, or still passes with it far on the wrong side. | Simulate the last deck and look at the output. A cell netlist that isn't the library's cell, or a supply without its voltage, makes it fail always. |
| `STA-SPC-016` | error | A simulation in the search for a setup, hold, recovery or removal time didn't end well, so the search stopped. The message says why. | Look at the simulator's log beside the deck. |
| `STA-SPC-017` | error | A directory's `manifest.tcl` or `results.tcl` can't be read, has something STA doesn't write, or the two don't belong together; or a deck is gone or was changed so that its margin, or the level of a glitch's width, can't be set. | Write the decks again with `sta_write_spice_decks`, then `sta_run_spice_correlation`; or run `sta_run_spice_library_check` again. |
| `STA-SPC-018` | error | `sta_write_spice_decks` can't use a path or glitch: it isn't one of a snapshot, timing changed since it was stored, or it isn't on the timing graph as stored; it was given none; or `-type crosstalk` is for a scenario without crosstalk. Or there is no SPICE setup of that name, or it is for another simulator than the decks. Or `sta_run_spice_library_check` has no such library, corner or cell, or the library's corners, or those of two libraries it simulates between, have different sections of the device models. | Run `sta_run` and take its paths and glitches. For a setup that changed, write the decks again. Choose the section with `-corner`. |
| `STA-SPC-019` | info | How many decks `sta_write_spice_decks` or `sta_run_spice_library_check` wrote, for how many paths, glitches or cells, and where. | |
| `STA-SPC-020` | warning | Some decks couldn't be made; the message has the first reason. | `manifest.tcl` has a reason (`-error`) for each. |
| `STA-SPC-021` | info, warning | How many values `sta_run_spice_correlation` or `sta_run_spice_library_check` measured; a warning when some failed, with the first reason. | Look at `.message` of the results, and at the simulator's log beside the deck. |
| `STA-SPC-022` | error | The results can't be stored as objects. `results.tcl` was written. | The message says why. |
