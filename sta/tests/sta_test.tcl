# sta's Tcl test (tcl_tests in le_extension.toml), run by `le test`
# through le_shell with every extension loaded. Any error fails it.

proc expect {what actual expected} {
    if {$actual ne $expected} {
        error "$what: expected \"$expected\", got \"$actual\""
    }
}

# A Technology, a cell and a current layout to place it in.
create_technology -database_units_microns 1000
create_library -name lib
create_design -library library:lib -name cell
create_design -library library:lib -name top
current_layout [create_layout -design design:top]

expect "no placements yet" [sta_placements] 0
create_placement -layout [current_layout] -name u1 -reference_design design:cell -placement_status UNPLACED
create_placement -layout [current_layout] -name u2 -reference_design design:cell -placement_status UNPLACED
expect "after placing two" [sta_placements] 2

# Help is registered like a core command's.
if {![string match "*placements*" [man sta_placements]]} {
    error "sta_placements has no help"
}
puts "sta Tcl test passed"
