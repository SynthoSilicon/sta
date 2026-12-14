# sta's commands, sourced by le_shell after Layout Engine's own procs.
#
# Each user-facing command is a proc that parses its arguments and calls a
# SWIG command (tcl/sta_tcl.cpp), then registers its help with
# register_command_help: that gives it `help`, `man` and tab completion like
# a core command, and makes it all or nothing - if it raises an error, its
# edits are rolled back.

proc sta_placements {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_placements \[-help\] - Returns how many placements the current layout has"
    }
    return [sta_placement_count_cmd]
}
register_command_help sta_placements \
    "sta_placements \[-help\]" \
    "Returns how many placements the current layout has." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }
