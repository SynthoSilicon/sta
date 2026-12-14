# sta_reset and the persistence rule of plan §4.4, run by `le test sta`
# through le_shell with every extension loaded. Any error fails it.

proc expect {what actual expected} {
    if {$actual ne $expected} {
        error "$what: expected \"$expected\", got \"$actual\""
    }
}

create_technology -database_units_microns 1000
create_library -name lib
create_design -library library:lib -name top

expect "sta_reset returns nothing" [sta_reset] ""
sta_reset
if {![catch {sta_reset extra}]} {
    error "sta_reset accepted an argument"
}
if {![string match "*timing engine*" [man sta_reset]]} {
    error "sta_reset has no help"
}

# Writing the database after STA ran saves no STA data (checked in C++ by
# reopening it; here the write itself must succeed).
set path [file join [expr {[info exists ::env(TMPDIR)] ? $::env(TMPDIR) : "/tmp"}] "sta_[pid]_engine_test.led"]
write_db $path
if {![file exists $path]} {
    error "write_db wrote nothing"
}
file delete $path
puts "sta engine Tcl test passed"
