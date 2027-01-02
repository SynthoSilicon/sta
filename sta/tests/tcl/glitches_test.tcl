# Glitch analysis (STA-123) from the shell: the report and
# its options, files, edits and undo. Any error fails it.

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
read_liberty [file join $::env(LE_LIBERTY_TEST_DATA_DIR) sta_tt_0p9v_nldm.lib]
create_library -name work
read_verilog -netlist -library work [file join $::env(LE_LIBERTY_TEST_DATA_DIR) cells.v] [file join $data verilog chain.v]
current_schematic [get_schematics -of design:chain]
sta_bind -top design:chain
sta_sdc_eval {
    create_clock -name c -period 10
    set_input_transition 0.08 [get_ports in]
    set_input_delay 1 -clock c [get_ports in]
    set_output_delay 1 -clock c [get_ports out]
}

# Before routing: n1's couplings are to neighbours nobody knows. A warning, and no report or file.
set file [file join [expr {[info exists env(TMPDIR)] ? $env(TMPDIR) : "/tmp"}] "sta_glitches_[pid].rpt"]
create_rc_corner -name typ
proc rc {net from to coupling other} {
    return [create_net_parasitics -rc_corner rc_corner:typ -net $net -source mock -node_count 2 \
        -node_pins [list $from $to] -node_pin_index {0 1} -res_a {0} -res_b {1} -res_ohms {0.4} \
        -cap_node {0 1} -cap_farads {0.003 0.003} -cc_node {1} -cc_other [list $other] -cc_other_node {0} -cc_farads [list $coupling]]
}
rc net:n1 pin:u1/Z pin:u2/A 0.006 {}
if {[report sta_glitches -file $file] ne "" || [file exists $file]} { error "a report without couplings" }
undo

# n1 has most of its capacitance to n2.
set n2 [rc net:n2 pin:u2/Z pin:u3/A 0.0001 {}]
rc net:n1 pin:u1/Z pin:u2/A 0.006 $n2
expect_match "how many nets" [report sta_glitches] {Nets with coupling capacitances: 2 of [0-9]+\n}
expect_match "summary" [report sta_glitches] {Summary: receivers with a glitch.*\n *0 +2 +[0-9.]+ +low_up *\n}
sta_set_option glitch_min_height 0.001
expect_match "fails" [report sta_glitches] {Glitches: 2 receivers fail.*-[0-9.]+ +[0-9.]+ +0.001 .*glitch_min_height +1 +n1 +u2/A +n2}
expect_match "neighbours" [report sta_glitches -neighbours -types {low_up high_down}] {u2/A: held through [0-9]+ ohm, from its transition times}

# Stored, for scripts to read.
if {[get_sta_glitches] ne ""} { error "glitches before an update" }
sta_run
if {[get_sta_glitches] ne ""} { error "glitches without glitch analysis" }
sta_set_option glitches true
set snapshot [sta_run -no_paths]
set found [get_sta_glitches -of $snapshot -filter {.type == LOW_UP && .slack < 0}]
if {[llength $found] != 2 || [llength [get_sta_glitches]] <= 2} { error "low_up: $found of [get_sta_glitches]" }
set at [get_sta_glitches -filter {.type == LOW_UP && .receiver == u2/A}]
expect_match "what is stored" [get_properties $at {.net .receiver_pin .limit_from .neighbours.net_name .stale}] {net:n1 pin:u2/A GLITCH_MIN_HEIGHT n2 (0|false)}
lassign [get_properties $at {.slack .height .limit}] slack height limit
if {abs($limit - $height - $slack) > 1e-9 || $slack >= 0} { error "$limit - $height isn't $slack" }
undo
expect_match "stale" [get_properties $at .stale] {^(1|true)$}
if {[catch {create_sta_glitch}] == 0} { error "a glitch made by hand" }
undo
expect_match "undone" [report sta_glitches] {\n *0 +2 +[0-9.]+ +low_up *\n}
expect_match "passing" [report sta_glitches -with_passing] {Glitches: 0 receivers fail.*u2/A}

sta_glitches -with_passing -digits 6 -file $file
sta_glitches -count 0 -file $file -append
set in [open $file]
set text [read $in]
close $in
file delete $file
expect_match "file" $text {Glitches: 0 receivers fail.*Summary}

expect_error "type" {*STA-RPT-001*} { sta_glitches -types up }
expect_error "unknown option" {*STA-*} { sta_glitches -worst }
expect_match "help" [sta_glitches -help] {glitches from neighbouring nets}

expect_match "one scenario's" [report sta_glitches -scenarios default] {Summary}
puts "sta glitches Tcl test passed"
