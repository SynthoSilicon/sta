# STA-003: the Tcl-list reference data still matches this Tcl, and the
# message commands work. Run by `le test sta` through le_shell.

proc expect {what actual expected} {
    if {$actual ne $expected} {
        error "$what: expected \"$expected\", got \"$actual\""
    }
}
proc expect_error {what script pattern} {
    if {![catch {uplevel 1 $script} message]} {
        error "$what: expected an error"
    }
    if {![string match $pattern $message]} {
        error "$what: error \"$message\" doesn't match \"$pattern\""
    }
}

# tests/data/util/tcl_lists.txt was captured from real Tcl; the C++ codec is
# tested against it (tcl_list_test.cpp). Check the capture against this Tcl.
set data [file join [file dirname [file normalize [info script]]] .. data util tcl_lists.txt]
set f [open $data r]
fconfigure $f -encoding utf-8
set n 0
while {[gets $f line] >= 0} {
    lassign [split $line "\t"] input canonical count
    set input [string map [list "\\\\" "\\" "\\n" "\n" "\\t" "\t"] $input]
    set canonical [string map [list "\\\\" "\\" "\\n" "\n" "\\t" "\t"] $canonical]
    expect "canonical form of {$input}" [list {*}$input] $canonical
    expect "length of {$input}" [llength $input] $count
    incr n
}
close $f
if {$n < 60} {
    error "only $n Tcl-list cases"
}

# Message commands.
sta_mute {STA-SDC-001 STA-LNK-002}
sta_unmute STA-SDC-001
sta_set_message_limit 50
sta_set_message_limit -id STA-SDC-001 3
expect_error "bad id" {sta_mute STA-XYZ-001} "*not a message id*"
expect_error "bad id in a list" {sta_mute {STA-SDC-001 bogus}} "*bogus*"
expect_error "negative limit" {sta_set_message_limit -1} "*0 or more*"
expect_error "limit not a number" {sta_set_message_limit many} "*integer*"
expect_error "unknown option" {sta_set_message_limit -foo 3} "*unknown option*"
sta_message_counts
foreach command {sta_mute sta_unmute sta_set_message_limit sta_message_counts} {
    if {[string length [man $command]] == 0} {
        error "$command has no help"
    }
}

# The messages so far as objects, up to date after each command.
set dir $::env(LE_LIBERTY_TEST_DATA_DIR)
set data [file normalize [file join [file dirname [file normalize [info script]]] .. data]]
expect "none yet" [get_sta_messages] {}
read_liberty [file join $dir sta_tt_0p9v_nldm.lib]
create_library -name work
read_verilog -netlist -library work [file join $dir cells.v] [file join $data verilog reg2reg.v]
current_schematic [get_schematics -of design:reg2reg]
sta_bind -top design:reg2reg
set bound sta_message:STA-LNK-010
expect "one for the summary" [get_sta_messages STA-LNK-010] $bound
expect "its fields" [get_properties $bound {.name .severity .count .printed .limit}] {STA-LNK-010 INFO 1 1 50}
expect "not muted" [string is false -strict [get_properties $bound .muted]] 1
if {[get_properties $bound .first_text] eq ""} { error "no text" }
sta_mute STA-LNK-010
expect "muted" [string is true -strict [get_properties $bound .muted]] 1
sta_bind -top design:reg2reg
expect "counted, not printed" [get_properties $bound {.count .printed}] {2 1}
sta_unmute STA-LNK-010
sta_set_message_limit -id STA-LNK-010 7
expect "told again" [list [string is true -strict [get_properties $bound .muted]] [get_properties $bound .limit]] {0 7}
expect "by severity" [lsearch [get_sta_messages -filter {.severity == INFO}] $bound] 0
expect_error "not made by hand" {create_sta_message -name x} "*"
expect_error "nor changed" {update_sta_message $bound -count 3} "*"
sta_reset
expect "a new start" [get_sta_messages] {}
puts "sta util Tcl test passed"
