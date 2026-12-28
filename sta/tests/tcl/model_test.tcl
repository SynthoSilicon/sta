# STA's database classes from Tcl (STA-006): sta_set_option and StaAnalysis
# through LE's generated commands, undo, and the command-name rule of plan
# §4.9 over every registered command. Any error fails it.

proc expect {what actual expected} {
    if {$actual ne $expected} {
        error "$what: expected \"$expected\", got \"$actual\""
    }
}

# Doubles read back as Tcl formats them (4.500000), so compare them as numbers.
proc expect_number {what actual expected} {
    if {![string is double -strict $actual] || $actual != $expected} {
        error "$what: expected $expected, got \"$actual\""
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

# No StaAnalysis until the first sta_set_option (plan §4.4).
expect "no analysis object yet" [get_sta_analyses] ""

expect "sta_set_option returns nothing" [sta_set_option crosstalk true] ""
expect "the first set makes sta_analysis:sta" [get_sta_analyses] "sta_analysis:sta"
expect "crosstalk round-trips" [string is true [get_properties sta_analysis:sta .crosstalk]] 1
expect "untouched options keep their defaults" [get_properties sta_analysis:sta .crosstalk_passes] 2

sta_set_option shared_clock_credit_edges EITHER
expect "a choice is stored" [string tolower [get_properties sta_analysis:sta .shared_clock_credit_edges]] "either"
sta_set_option statistical_sigmas 4.5
expect_number "a number is stored" [get_properties sta_analysis:sta .statistical_sigmas] 4.5

# Times are in the user units: ns by default.
sta_set_option shared_clock_credit_below 0.5
expect_number "a time reads in user units" [get_properties sta_analysis:sta .shared_clock_credit_below] 0.5

# undo reverts one sta_set_option at a time.
sta_set_option crosstalk_passes 5
expect "set" [get_properties sta_analysis:sta .crosstalk_passes] 5
undo
expect "undo reverts sta_set_option" [get_properties sta_analysis:sta .crosstalk_passes] 2

# Errors carry their message ids, and change nothing.
expect_error "unknown option" "*STA-API-004*" {sta_set_option crosstalks true}
expect_error "bad switch" "*STA-API-005*" {sta_set_option crosstalk maybe}
expect_error "out of range" "*STA-API-005*" {sta_set_option crosstalk_min_share 1.5}
expect_error "missing value" "*expected an option and its value*" {sta_set_option crosstalk}
expect_number "a refused set changes nothing" [get_properties sta_analysis:sta .crosstalk_min_share] 0.03

# LE's generated update is checked the same way.
expect_error "update_sta_analysis is checked" "*STA-API-005*" {update_sta_analysis sta_analysis:sta -crosstalk_min_share 2}
update_sta_analysis sta_analysis:sta -crosstalk_small_chance 0.25
expect_number "update_sta_analysis edits an option" [get_properties sta_analysis:sta .crosstalk_small_chance] 0.25
if {[info commands create_sta_analysis] ne ""} {
    error "create_sta_analysis exists: StaAnalysis is made only by sta_set_option"
}

# Deleting it puts every option back to its default.
delete_sta_analysis sta_analysis:sta
expect "deleted" [get_sta_analyses] ""
sta_set_option crosstalk false
expect_number "a new object starts from the defaults" [get_properties sta_analysis:sta .statistical_sigmas] 3.0

if {![string match "*sta_analysis:sta*" [man sta_set_option]]} {
    error "sta_set_option has no help"
}

# Plan §4.9: no STA command reads like one LE generates for STA's classes.
# STA's commands are the sta_* procs (not the SWIG *_cmd layer); the
# generated ones are every command with sta in the middle.
set mine {}
foreach command [info commands sta_*] {
    if {![string match *_cmd $command]} {
        lappend mine $command
    }
}
set generated [info commands *_sta_*]
if {[llength $generated] == 0} {
    error "found no generated commands for STA's classes"
}
expect "STA's commands follow the naming rule" [sta_check_command_names_cmd $mine $generated] ""
if {[sta_check_command_names_cmd {sta_update_analysis} $generated] eq ""} {
    error "the naming check missed sta_update_analysis"
}
puts "sta model Tcl test passed"
