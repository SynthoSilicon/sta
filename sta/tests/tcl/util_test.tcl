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
sta_suppress_message {STA-SDC-001 STA-LNK-002}
sta_unsuppress_message STA-SDC-001
sta_set_message_limit 50
sta_set_message_limit -id STA-SDC-001 3
expect_error "bad id" {sta_suppress_message STA-XYZ-001} "*not a message id*"
expect_error "bad id in a list" {sta_suppress_message {STA-SDC-001 bogus}} "*bogus*"
expect_error "negative limit" {sta_set_message_limit -1} "*0 or more*"
expect_error "limit not a number" {sta_set_message_limit many} "*integer*"
expect_error "unknown option" {sta_set_message_limit -foo 3} "*unknown option*"
sta_report_messages
foreach command {sta_suppress_message sta_unsuppress_message sta_set_message_limit sta_report_messages} {
    if {[string length [man $command]] == 0} {
        error "$command has no help"
    }
}
puts "sta util Tcl test passed"
