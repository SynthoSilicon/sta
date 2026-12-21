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
| `STA-API-002` | error | A `-regexp` pattern isn't a valid regular expression. | Fix the pattern (ECMAScript syntax; it must match the whole name). |
| `STA-API-003` | error | A Tcl list is malformed: an unmatched brace or quote, or text right after a closing brace or quote. | Fix the quoting of the list. |
| `STA-API-004` | error | `sta_set_option` was given an option it doesn't have. | Use one of the options listed in `COMMANDS.md` (`report_properties sta_analysis:sta` shows them once one is set). |
| `STA-API-005` | error | An option's value is of the wrong kind or out of its range, from `sta_set_option` or `update_sta_analysis`. | Give a value of the kind and range listed in `COMMANDS.md`. |

## LNK: Linking

| Id | Severity | When | What to do |
|---|---|---|---|
| `STA-LNK-001` | error | `sta_link` has no design: no `-top` and no current Layout or Schematic, a `-top` that isn't a design, or a design with no Schematic. | Read the Verilog netlist (`read_verilog -netlist`), make a Layout or Schematic current, or give `-top`. |
| `STA-LNK-002` | error | Instances with no design (placeholders; up to ten are named). | Read the missing modules or Liberty cells, or link with `-allow_black_boxes`. |
| `STA-LNK-003` | warning | An instance whose design is neither a Liberty cell nor a netlist with instances: a black box, whose pins get no timing arcs. | Read the library that has the cell, or the module's netlist. |
| `STA-LNK-004` | warning | A leaf's input pin is unconnected. | Connect it, or set a case constant once SDC is supported. |
| `STA-LNK-005` | error | A net has several drivers and they aren't all three-state outputs. The link still succeeds. | Fix the netlist. |
| `STA-LNK-006` | warning | A net has loads and no driver (and no bidirectional or unknown-direction pin). | Drive it, or constrain it as an input. |
| `STA-LNK-007` | warning | An instance has a database pin its Liberty cell has neither as a signal pin nor as a `pg_pin`. | Check that the netlist and the library match. |
| `STA-LNK-008` | warning | A hierarchical instance has a pin with no port of the same name in its design: that connection is dropped. | Fix the netlist. |
| `STA-LNK-009` | error | A design is instantiated inside itself. | Fix the netlist. |
| `STA-LNK-010` | info | `sta_link`'s summary: leaf instances, black boxes, hierarchical instances, pins, ports and nets. | None. |

## SDC: Constraints

| Id | Severity | When | What to do |
|---|---|---|---|
| `STA-SDC-001` | error | A command in an SDC file that STA doesn't know. | Remove it, or use `-continue_on_error` to skip it. |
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
| `STA-SDC-014` | error | `current_design` names no design, or one other than the linked one. | Name the linked design, or link another (`sta_link -top`). |
| `STA-SDC-015` | error | `current_instance` names no hierarchical instance, goes above the top, or no design is linked. | Fix the path, or `sta_link` first. |
| `STA-SDC-016` | error | `sta_read_sdc` failed: the file and line, then the error. Nothing the file did is kept. | Fix that line, or read with `-continue_on_error`. |
| `STA-SDC-017` | warning | With `-continue_on_error`, a failing command was skipped (its error follows). | Fix it if it matters. |
| `STA-SDC-018` | error | No such mode, or a mode that can't be made or updated. | Check the mode's name. |
| `STA-SDC-019` | error | `sta_read_sdc` can't read the file. | Check the path. |
| `STA-SDC-020` | info | A synthesis-only command was accepted and ignored. | None. |
| `STA-SDC-021` | error | An object query with no linked design (netlist objects) or no library loaded (library objects). | Read a netlist and `sta_link`, or `liberty_read`. |
| `STA-SDC-022` | error | A malformed `-filter` expression, or a value that can't be compared with the attribute (a number with text, a boolean with `<`). | Fix the expression (grammar in `COMMANDS.md`). |
| `STA-SDC-023` | error | A token that names nothing in the linked design or the loaded libraries. | Check the object; tokens come from the `get_*` commands. |
| `STA-SDC-024` | warning | A bare name matches objects of two classes; the first in the lookup order (ports, pins, cells, nets, library objects) is used. | Use a `get_*` command to say which. |
| `STA-SDC-025` | error | A bare name matches no object of the classes the argument takes (a warning, skipped, with `-quiet`). | Check the name and the current instance. |
| `STA-SDC-026` | error | An attribute the object's class doesn't have. | See the attribute table in `COMMANDS.md`. |
| `STA-SDC-027` | error | An object of a class the argument doesn't take (`get_ports -of_objects` a cell). | Give objects of the classes listed. |
| `STA-SDC-028` | warning | A `get_*` pattern matched nothing. | Check the pattern, or add `-quiet`. |
| `STA-SDC-030` | error | A clock's period isn't positive, or its waveform has an odd number of edges, edges that don't increase, or doesn't fit in one period. | Fix `-period` or `-waveform`. |
| `STA-SDC-031` | error | A generated clock without exactly one of `-divide_by`, `-multiply_by` and `-edges`, or with `-duty_cycle` without `-multiply_by`, `-edge_shift` without `-edges` or of another length, or bad edges. | Fix the options. |
| `STA-SDC-032` | error | A generated clock without one master pin (`-source`), or with more than one `-master_clock`. | Give one `-source` pin or port. |
| `STA-SDC-033` | error | A clock without a name: a virtual clock needs `-name`. | Add `-name`. |
| `STA-SDC-034` | info or warning | A clock was redefined (same name; info), or replaced another on the same source (warning). | Use `-add` to keep both. |
| `STA-SDC-035` | error | `set_clock_latency -early` or `-late` without `-source`. | Add `-source`. |
| `STA-SDC-036` | error | `set_clock_uncertainty` with only one of `-from`/`-to`, with both objects and `-from`/`-to`, or with neither. | Use one form. |
| `STA-SDC-037` | error | `set_clock_groups` without a kind, without a non-empty group, or with `-allow_paths` not asynchronous. | Fix the options. |
| `STA-SDC-038` | error | A negative transition, pulse width or borrowing limit, or `set_clock_jitter` without `-cycle` or `-duty_cycle`. | Fix the value. |
| `STA-SDC-039` | error | `set_sense` without a sense, with an unknown `-pulse` or `-type`, or `set_clock_sense -clock`. | Fix the options. |
| `STA-SDC-040` | error | The database refused a constraint for another reason (the text says why). | Report it if unexpected. |
| `STA-SDC-041` | error | `set_input_delay`/`set_output_delay` with `-clock_fall` or `-level_sensitive` but no `-clock`, more than one `-clock`, or a `-reference_pin` that isn't a pin. | Fix the options. |
| `STA-SDC-042` | error | `set_driving_cell` without `-lib_cell`, with a cell no loaded library has, a `-pin` that isn't an output (or none given for a cell with several outputs), or a `-from_pin` with no arc to it. | Check the cell's pins (`liberty_report`). |
| `STA-SDC-043` | error | `set_disable_timing -from`/`-to` on an object that isn't a cell or library cell, or naming a pin the cell doesn't have. | Fix the pin names or objects. |
| `STA-SDC-044` | error | `set_data_check` without both a `-from` and a `-to` pin. | Give both. |
| `STA-SDC-045` | warning | An option STA records (and writes back) but doesn't apply yet. | None, or leave it out. |
| `STA-SDC-046` | error | `set_case_analysis` with a value other than 0, 1, zero, one, rising, falling. | Fix the value. |
| `STA-SDC-050` | error | A timing exception or `group_path` without any `-from`, `-through` or `-to`. | Give the paths it applies to. |
| `STA-SDC-051` | error | `group_path` without `-name` or `-default`, with both, with a name starting `**`, or `-default` with `-weight`/`-critical_range`. | Fix the options. |
| `STA-SDC-052` | error | An operating condition, wire load model, selection group or library that no loaded library has. | Check the name, or read the library first. |
| `STA-SDC-053` | error | A bad value or combination for the operating-condition, wire-load, voltage-area, level-shifter or power commands (the text says which). | Fix the options. |
| `STA-SDC-054` | info | `set_min_porosity`, dropped from SDC 2.2, was ignored. | None. |
| `STA-SDC-055` | error | `sta_write_sdc` couldn't write its file. | Check the path and permissions. |

## SCN: Scenarios

| Id | Severity | When | What to do |
|---|---|---|---|
| `STA-SCN-001` | error | A scenario names a mode or corner that doesn't exist. | Make the mode or corner first. |
| `STA-SCN-002` | error | A corner's process or voltage, or a supply voltage, is negative. | Give a value of zero or more. |
| `STA-SCN-003` | error | Deleting a mode or corner that a scenario uses. | Delete the scenario, or point it at another mode or corner, first. |
| `STA-SCN-004` | error | A corner names a library that isn't loaded, when it is bound for timing. | Read it with `liberty_read`, or fix the corner's library names. |
| `STA-SCN-005` | error | `sta_set_active_scenarios` names a scenario that doesn't exist. | Check the names with `get_sta_scenarios`. |
| `STA-SCN-006` | error | Making the default scenario, or changing a scenario's `active` flag, failed. | The message says why. |
| `STA-SCN-007` | error | A corner that doesn't exist, asked for by the engine. | Make it with `create_sta_corner`. |

## PAR: Parasitics

| Id | Severity | Meaning | What to do |
|---|---|---|---|
| `STA-PAR-001` | warning or error | A net's RC network is malformed: a node index past the node count, arrays of different lengths, or a negative or non-finite resistance, capacitance or scale. Reading the parasitics warns and ignores that net's network (Layout Engine's shape check gives the reason); a calculation on it is an error. | Fix the extractor or the SPEF file that wrote it. |
| `STA-PAR-002` | error | The moments of a net's RC network with loops didn't converge. | Report it with the network; check for resistors of wildly different sizes. |
| `STA-PAR-003` | warning | A `NetParasitics` names a net the linked design doesn't have (another design, or an occurrence that no longer exists); it is ignored. | Extract the design being timed, or link the design the parasitics are for. |
| `STA-PAR-004` | error | A SPEF file doesn't parse: a missing value, name or `*END`, a keyword where it isn't allowed, an unclosed string or comment, a negative value, or a file that doesn't start with `*SPEF`. Nothing is read. | Fix the file at the line given. |
| `STA-PAR-005` | error | A SPEF unit (`*T_UNIT`, `*C_UNIT`, `*R_UNIT`, `*L_UNIT`) isn't one SPEF has, or a `sta_read_spef` scale is negative. | Use `NS`/`PS`, `PF`/`FF`, `OHM`/`KOHM`, `HENRY`/`MH`/`UH`/`NH`. |
| `STA-PAR-006` | warning | Nets in a SPEF file aren't in the linked design; they are skipped (one message, with the count and the first). | Check the design linked, `-path`, and the file's divider. |
| `STA-PAR-007` | warning | `*CONN` entries name pins or ports the design doesn't have on that net; they become plain nodes. | Check the netlist matches the extracted design. |
| `STA-PAR-008` | warning | SPEF content that isn't read: inductors (`*INDUC`), physical nets and hierarchical `*DEFINE`s, with counts. | None; extract without them, or flatten the SPEF. |
| `STA-PAR-009` | error | A SPEF file can't be read or written. | Check the path. |
| `STA-PAR-010` | warning | Coupling capacitances reach nodes of nets not in the file; they are grounded instead. | Read the whole design's SPEF in one file. |
| `STA-PAR-011` | info | `sta_read_spef`'s summary: nets read, new and replaced. | None. |
| `STA-PAR-012` | error | `sta_write_spef` (or another command taking `-rc_corner`) names no RC corner, or none was given and there are none or several. | Give `-rc_corner` with an existing corner (`get_rc_corners`). |

## GRF: Timing graph

| Id | Severity | When | What to do |
|---|---|---|---|
| `STA-GRF-003` | warning | A corner's libraries have no cell of a leaf's name: its arcs are disabled in that corner (once per cell). | Add the library to the corner's link libraries. |
| `STA-GRF-004` | warning | A corner's cell has no arc matching corner 0's (same from and to pins, `timing_type`, `when` and `timing_sense`): that edge is disabled in that corner (once per cell and arc). | Check that the corners' libraries describe the same cells. |
| `STA-GRF-005` | warning | A combinational loop (its pins, up to ten, are named) was broken by disabling one edge: the lowest-id edge entering the loop's lowest-id pin from inside it. The same netlist always breaks at the same edge. | Break it where you mean to with `set_disable_timing` (STA-033), which is respected instead. |
