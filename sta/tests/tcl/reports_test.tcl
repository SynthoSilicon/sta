# The reports on clocks, constraints, nets and failures (STA-071) from the shell:
# their options, files, errors and help, and that they follow edits. Any error fails it.

proc expect_match {what text pattern} {
    if {![regexp $pattern $text]} {
        error "$what: expected $pattern in:\n$text"
    }
}

proc expect_error {what pattern script} {
    if {![catch {uplevel 1 $script} message]} {
        error "$what: no error"
    }
    if {![string match $pattern $message]} {
        error "$what: expected an error matching \"$pattern\", got \"$message\""
    }
}

# What a command that prints a report wrote.
proc report {args} {
    {*}$args
    return [sta_last_result_cmd]
}

set data [file normalize [file join [file dirname [file normalize [info script]]] .. data]]
liberty_read [file join [liberty::test_data] sta_tt_0p9v_nldm.lib]
create_library -name work
read_verilog -netlist -library work [file join [liberty::test_data] cells.v] [file join $data verilog reg2reg.v]
current_schematic [get_schematics -of design:reg2reg]
sta_bind -top design:reg2reg

expect_match "no clocks" [report sta_clocks] {There are no clocks}
sta_sdc_eval {
    create_clock -name clk -period 0.25 [get_ports clk]
    set_propagated_clock [get_clocks clk]
    set_input_delay 0.05 -clock clk [get_ports {a b rst_n}]
    set_output_delay 0.1 -clock clk [get_ports out]
}

expect_match "clocks" [report sta_clocks] {\n *0.250 +0.000 0.125 +computed +3 +clk +clk\n}
undo
redo
expect_match "after redo" [report sta_clocks -clocks clk -digits 1] {computed}
expect_match "clock object" [report sta_clocks -clocks sta_clock:default/clk] {computed}

expect_match "skew" [report sta_clock_skew -count 1] {clk rise}
expect_match "shared" [report sta_shared_clock -from r1 -to r3 -check setup] {ckb/Z\n.*Credit}
expect_match "shared, by pin" [report sta_shared_clock -from pin:r1/CK -to pin:r3/CK] {hold}

set before [report sta_failures]
expect_match "failures" $before {setup}
set summary [report sta_failures -count 0]
expect_match "summary only" $summary {setup}
expect_match "summary" [report sta_summary] {\mclk\M}
sta_sdc_eval { create_clock -name clk -period 25 [get_ports clk] }
# (The dates differ anyway.)
proc body {text} { regsub -line {^sta [0-9.]+, .*$} $text "" text; return $text }
if {[body [report sta_failures -count 0]] eq [body $summary]} { error "sta_failures doesn't follow the clock" }
undo

expect_match "net" [report sta_net net:n1] {RC from: none}
expect_match "net by name" [report sta_net n1] {g2/A1}

expect_match "none" [report sta_exceptions] {There are no exceptions}
sta_sdc_eval {
    set_multicycle_path 2 -setup -to [get_pins r3/D]
    set_false_path -to [get_pins r3/D]
}
expect_match "unused" [report sta_exceptions -unused] {decide nothing: 1\n.*multicycle}
undo

expect_match "tie" [report sta_constants] {TIEHI_X1 +tie/Z}
sta_sdc_eval { set_disable_timing [get_cells g1] }
expect_match "disabled" [report sta_cut_arcs -reasons disabled] {g1/A -> Z}
undo
expect_match "undone" [report sta_cut_arcs -reasons disabled] {\n *0 +disabled}
expect_match "units" [report sta_units] {time}

expect_error "without the option" {*STA-RPT-001*time_unconstrained_data*} { sta_paths -check unconstrained }
sta_set_option time_unconstrained_data true
sta_paths -check unconstrained
sta_set_option time_unconstrained_data false

# Paths timed on their own: by the flag, by the option, and not at all.
expect_match "timed on its own" [report sta_paths -path_recalc worst] {with its own transitions}
expect_match "listed" [report sta_paths -path_recalc listed -list] {Before}
sta_set_option path_recalc worst
expect_match "by the option" [report sta_paths] {with its own transitions}
if {[string match "*with its own transitions*" [report sta_paths -path_recalc off]]} { error "-path_recalc off has no effect" }
undo
if {[string match "*with its own transitions*" [report sta_paths]]} { error "undo leaves path_recalc on" }
expect_error "path_recalc" {*STA-*path_recalc*} { sta_paths -path_recalc nope }

set file [file join [expr {[info exists env(TMPDIR)] ? $env(TMPDIR) : "/tmp"}] "sta_reports_[pid].rpt"]
sta_clocks -file $file
foreach command {sta_clock_skew sta_failures sta_summary sta_exceptions sta_constants sta_cut_arcs sta_units} {
    $command -file $file -append
}
sta_net n1 -file $file -append
sta_shared_clock -from r1 -to r3 -file $file -append
set f [open $file]
set text [read $f]
close $f
file delete $file
expect_match "all in the file" $text {sta_clocks.*sta_clock_skew.*sta_failures.*sta_summary.*sta_exceptions.*sta_constants.*sta_cut_arcs.*sta_units.*sta_net.*sta_shared_clock}

foreach command {sta_clocks sta_clock_skew sta_shared_clock sta_net sta_failures sta_summary sta_exceptions sta_constants sta_cut_arcs sta_units sta_voltages} {
    expect_match "help" [$command -help] "^$command .* - Prints "
    expect_error "$command: unknown option" {*STA-*} [list $command -nope]
}
expect_error "count" {*STA-RPT-001*} { sta_failures -count -1 }
expect_error "scenario" {*STA-SCN-005*} { sta_clocks -scenarios nope }
expect_error "reason" {*STA-RPT-001*} { sta_cut_arcs -reasons slow }
expect_error "net" {*STA-RPT-003*} { sta_net nope }
