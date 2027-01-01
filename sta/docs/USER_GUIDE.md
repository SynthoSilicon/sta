# sta user guide

How to time a design with sta, from the first report to several corners, crosstalk and a comparison
with SPICE. [`COMMANDS.md`](COMMANDS.md) has every option of each command, [`OBJECTS.md`](OBJECTS.md)
every object and field, [`MESSAGES.md`](MESSAGES.md) every message, and [`API.md`](API.md) timing from C++.

The examples run in one `le_shell` session, in order, on a small design:

| File | |
|---|---|
| `slow.lib`, `fast.lib` | The cells' Liberty libraries, named `slow` and `fast` inside |
| `cells.v` | The same cells as empty Verilog modules. LEF does as well (`read_lef`) |
| `top.v` | The netlist, module `top` |
| `top.sdc` | Its constraints |
| `top.spef` | Its extracted wires |

## One corner

```tcl
create_technology -database_units_microns 1000   ;# without LEF, which has it; editing needs it
read_liberty slow.lib
create_library -name work
read_verilog -netlist -library work cells.v top.v
current_schematic [get_schematics -of design:top]
sta_bind -top design:top
sta_read_sdc top.sdc
sta_run
```

`sta_bind` finds the library cell of each instance and says what doesn't fit. `sta_run` works timing out
and prints the worst slack for setup and hold. Nothing here says a corner, so sta uses one called
`default` with every library that is loaded.

Wires have no delay until there is RC for them:

```tcl
create_rc_corner -name typical
read_spef -rc_corner typical top.spef
sta_run
```

### Before you believe the slack

```tcl
sta_audit
```

`sta_audit` looks for what is not timed, or not exactly: registers without a clock, inputs without a delay,
endpoints that nothing checks, nets without RC. A slack that looks good because half of the design has no
clock is the most common mistake, so do this first with every new design.

```tcl
sta_coverage
```

`sta_coverage` counts the timing checks that at least one scenario times, and says why the others never are,
with the line of the SDC or UPF command behind it.

### Reports

```tcl
sta_summary
sta_failures
sta_paths
sta_paths -check setup -count 5 -with_clocks -columns {slew load}
sta_paths -to r3/D -list
```

- `sta_summary` has one line for each scenario, and one for each path group.
- `sta_failures` has everything that fails, of every kind: slack, clock pulses, and limits on transition times,
  capacitance and fanout.
- `sta_paths` shows the worst path of each kind of check. `-list` gives one line for each path.

Every report takes `-file name` to write a file instead.

To see where one delay comes from, down to the library table and the wire:

```tcl
sta_explain_delay -from g1/A -to g1/Z
sta_net n1
```

## Results as objects

`sta_run` stores its worst paths, and everything that fails, as database objects. They are read as any
other object is, so a script never has to take a report apart:

```tcl
sta_run -count 100
foreach path [get_sta_paths -filter {.slack < 0}] {
    puts "[get_properties $path .start] to [get_properties $path .end]: [get_properties $path .slack]"
}
set worst [lindex [get_sta_paths] 0]
get_properties $worst .steps.name
report_properties $worst
```

Timing at a pin, a net or a cell is a property of it. It is worked out when it is read:

```tcl
get_properties pin:g1/Z .sta_setup_slack
get_pins -of [get_instances] -filter {.sta_setup_slack < 0.1}
```

The stored paths are of the last `sta_run`, and `.stale` says that something changed since. The properties of
pins, nets and cells are always as the design is now.

## After an edit

Edit the design or the constraints and ask again. Only what the edit affects is worked out again:

```tcl
set before [get_properties pin:r3/D .sta_setup_slack]
sta_sdc_eval { set_clock_uncertainty 0.02 [get_clocks clk] }
set after [get_properties pin:r3/D .sta_setup_slack]
undo

update_instance instance:ckb -reference_design design:BUF_X2
sta_run -no_paths
undo
```

`undo` takes back a constraint as it does any other edit, and the timing follows. `sta_run -no_paths` prints the worst
slack and stores no paths, which is the quickest in a loop.

## Several corners and modes

A **mode** is a set of constraints, a **corner** says which libraries, wires, voltage and temperature, and a
**scenario** is a mode timed at a corner. Scenarios are timed together, on one graph.

```tcl
read_liberty fast.lib
create_sta_corner -name slow -library_names slow -temperature 125 -rc_corner typical
create_sta_corner -name fast -library_names fast -temperature -40 -rc_corner typical

sta_read_sdc -mode func top.sdc
sta_read_sdc -mode test top.sdc
sta_sdc_eval -mode test { set_case_analysis 0 [get_ports b] }

create_sta_scenario -name func_slow -mode sta_mode:func -corner sta_corner:slow -hold false
create_sta_scenario -name func_fast -mode sta_mode:func -corner sta_corner:fast -setup false
create_sta_scenario -name test_fast -mode sta_mode:test -corner sta_corner:fast -setup false
sta_use_scenarios {func_slow func_fast test_fast}
sta_show_scenarios
sta_run
sta_summary
```

Reports cover every active scenario and say which one each line is of. `-scenarios` keeps to some of them, and
`sta_use_scenarios` changes which are active. A property such as `.sta_setup_slack` is the worst of the active
scenarios, and from the first `current_sta_scenario` on, that of the current one:

```tcl
sta_paths -scenarios func_fast
get_properties pin:r3/D .sta_setup_slack         ;# the worst of them
current_sta_scenario sta_scenario:func_slow
get_properties pin:r3/D .sta_setup_slack         ;# func_slow's
```

## Variation

There are three ways to allow for cells that aren't as the library says, from coarse to fine:

```tcl
sta_sdc_eval -mode func { set_timing_derate -early 0.95 }        ;# every delay by a factor
create_sta_cell_variation -corner sta_corner:slow -ratio 0.05    ;# each cell by its own standard deviation
sta_paths -check setup -columns {derate sigma}
```

- **Derates** (`set_timing_derate`) make every path worse by the same share.
- **Derates by depth** (`create_sta_depth_derate`, `sta_depth_derates`) are smaller for longer paths.
- **Statistical timing** adds deviations up along each path. A library with LVF tables turns it on by itself, and so does
  `create_sta_cell_variation`. The slack is then the mean less three standard deviations (`statistical_sigmas`).

The cells that a launching and a capturing clock share can't be early and late at once. sta gives that part back by
itself (`shared_clock_credit`), and `sta_shared_clock` shows how much between two registers.

## Crosstalk and glitches

Both need wires with coupling capacitances, as most extracted SPEF files have.

```tcl
sta_set_option crosstalk true
sta_set_option glitches true
sta_run
sta_crosstalk_nets -count 5
sta_glitches
sta_paths -check setup -columns crosstalk
```

Crosstalk makes late paths later and early ones earlier, by what the neighbours do that can switch at the same
time. A glitch is a bump on a net that should be still. It fails where a register, latch or clock pin could take it for a
change. Where your library has CCS noise data, a glitch that dies out in the gates before one isn't a failure
(`sta_glitches`, `Through gates`). To turn either on in some scenarios only, use the scenario's own switches:

```tcl
sta_set_option crosstalk false
sta_set_option glitches false
update_sta_scenario sta_scenario:func_slow -crosstalk true -noise true
sta_run
```

## Voltages

A library is made for one voltage. Delays for a voltage in between can be interpolated, once it is measured how far off
that is with the libraries you have. `sta_analyze_voltage_scaling` does so, and stores the answer as an object:

```
read_liberty cells_0v72.lib cells_0v80.lib cells_0v88.lib
sta_analyze_voltage_scaling -libraries {cells_0v72 cells_0v80 cells_0v88}
sta_show_voltage_models
```

It needs at least three libraries that differ only in voltage. With transistor netlists,
`sta_run_spice_library_check -voltages` measures the same against SPICE (`COMMANDS.md`, "Voltage models"). With
`sta_set_option voltage_scaling interpolate`, cells whose supplies are at a voltage in between are then interpolated, with
margins for the error that was measured (`COMMANDS.md`, "sta_voltages").

## Several supplies: power intent

A design with more than one supply needs to say which cell has which, what can be switched off and what isolates it. That is
its power intent, in UPF. These examples start a new session, with a design of two domains: `PD_AON` at 0.9 V, which is always on, and
`PD_CORE` at 0.72 V, which can be switched off.

| File | |
|---|---|
| `v90.lib`, `v72.lib` | The same cells at 0.9 V and at 0.72 V |
| `chip.v`, `chip.sdc` | The netlist, module `chip`, and its constraints |
| `chip.upf` | Its power intent |

```tcl
create_technology -database_units_microns 1000
read_liberty v90.lib v72.lib
create_library -name work
read_verilog -netlist -library work cells.v chip.v
current_schematic [get_schematics -of design:chip]
read_upf chip.upf
sta_bind -top design:chip
sta_supplies
sta_supplies -cells {u_core/* u_aon/*}
```

Read the netlist first: `read_upf` looks its names up in the design. `sta_supplies` shows each domain and supply, and
with `-cells` which supply each power pin has and why. Check this before any timing.

```tcl
create_sta_corner -name typical -library_names {v90 v72}
create_sta_mode -name run -power_state PD_CORE.RUN
create_sta_mode -name sleep -power_state PD_CORE.SLEEP
foreach mode {run sleep} {
    sta_read_sdc -mode $mode chip.sdc
    create_sta_scenario -name $mode -mode sta_mode:$mode -corner sta_corner:typical
}
sta_voltages
sta_run
sta_summary
```

- **The corner has the libraries of every voltage.** Each cell gets the one for its own supplies' voltages. A cell that none fits is
  an error, unless it can be interpolated ("Voltages", above). For IP that has no such library, and whose timing doesn't
  matter, `create_sta_voltage_exception -corner sta_corner:typical -cells {IP_*}` takes the nearest one; `sta_audit` lists those cells.
- **A mode names its power state.** What is off in it has no paths and no checks, and isolation cells hold their output.
  Without one, everything is on.
- **The voltages** are the power state's. Those of a slow or a fast corner are usually others: give them with
  `create_sta_supply_voltage -corner sta_corner:slow -name VDD_AON -voltage 0.81`.

`sta_voltages` shows what is on and at which voltage, `sta_cut_arcs -reasons off` what isn't timed for that reason, and
`sta_audit` what looks wrong: signals between voltages without a level shifter, outputs of a domain that can be off without isolation,
and always-on cells on a supply that is switched.

```tcl
sta_voltages -scenarios sleep
sta_cut_arcs -scenarios sleep -reasons off
sta_audit
sta_paths -scenarios run
```

Here `sta_audit` finds two pins of the core at 0.72 V that are driven at 0.9 V with no level shifter between.
`write_db` saves the power intent with the design.

## Comparing with SPICE

With the cells' transistor netlists and the foundry's device models, your own simulator can check the paths that
matter. Say once what to simulate with:

```tcl
create_sta_spice_setup -name nominal -simulator NGSPICE -cell_netlists cells.sp
create_sta_spice_model -setup sta_spice_setup:nominal -file models.lib -section tt
```

Then write decks for some paths, simulate them, and look at the differences:

```tcl
sta_use_scenarios func_slow
sta_run -count 5
sta_write_spice_decks -setup sta_spice_setup:nominal -paths [lrange [get_sta_paths] 0 1] -dir decks
sta_run_spice_correlation -dir decks
sta_show_spice_correlation -dir decks
get_sta_correlation_results -filter {.relative_error > 0.05}
```

When a cell is off, check the library itself first: `sta_run_spice_library_check` compares its tables with the
transistors, and needs no design.

## Saving

```tcl
write_db top.led
```

The file has the design and what you set up: constraints, corners, modes, scenarios, options, derates and SPICE setups.
It has no libraries, no RC and no results. So in a new session, read the libraries and the wires again and run:

```
read_db top.led
read_liberty slow.lib fast.lib
create_rc_corner -name typical
read_spef -rc_corner typical top.spef
sta_run
```

To give the constraints to another tool, write them as SDC:

```tcl
sta_write_sdc -mode func func.sdc
```

## When something looks wrong

| You see | Look at |
|---|---|
| No slack at an endpoint | `sta_coverage` says why, and which command is behind it, for what no scenario times. `sta_audit -only endpoint_unchecked` has each scenario's |
| A path that can't happen | `sta_constants` and `sta_cut_arcs` show what is switched off. `set_false_path` and `set_case_analysis` switch off more |
| An exception that does nothing | `sta_exceptions` shows what each one applies to |
| A clock that isn't where it should be | `sta_clocks`, then `sta_clock_skew` |
| A delay that is too long | `sta_explain_delay` shows its table look-up and its wire |
| A message such as `STA-DLY-002` | `MESSAGES.md` says what it means and what to do |
| Too many messages | `sta_mute STA-DLY-002`, or `sta_set_message_limit`; `sta_message_counts` still counts them |

For the options of a command, use `help sta_paths` or `sta_paths -help`.
