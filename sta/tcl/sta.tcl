# sta's user-facing commands, sourced by le_shell after Layout Engine's own
# procs. Each proc parses its flags, calls a SWIG command (tcl/sta_tcl_*.cpp)
# and raises Tcl errors; register_command_help right after it gives it
# `help`, `man`, completion and all-or-nothing rollback (§4.9).

proc sta_reset {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_reset \[-help\] - Discards all timing state and starts an empty timing engine"
    }
    if {[llength $args] != 0} {
        error "sta_reset: unexpected arguments: $args"
    }
    sta_reset_cmd
    return
}
register_command_help sta_reset \
    "sta_reset \[-help\]" \
    "Discards the session's timing engine (compiled inputs, timing results and caches) and starts an empty one. Database objects are not changed." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

namespace eval sta {}

# Raises the error a SWIG command recorded when it returned non-zero.
proc sta::_check {command status} {
    if {$status != 0} {
        error "$command: [sta_last_error_cmd]"
    }
}

proc sta_suppress_message {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_suppress_message \[-help\] ids - Stops printing the messages with these ids; they are still counted"
    }
    if {[llength $args] != 1} {
        error "sta_suppress_message: expected one argument, a list of message ids"
    }
    set ids [lindex $args 0]
    foreach id $ids { sta::_check sta_suppress_message [sta_check_message_id_cmd $id] }
    foreach id $ids { sta::_check sta_suppress_message [sta_suppress_message_cmd $id] }
    return
}
register_command_help sta_suppress_message \
    "sta_suppress_message \[-help\] ids" \
    "Stops printing the messages with these ids (STA-<AREA>-<nnn>). They are still counted in sta_report_messages." \
    {
        {<ids> {type str required 1 description {A list of message ids}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_unsuppress_message {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_unsuppress_message \[-help\] ids - Prints the messages with these ids again"
    }
    if {[llength $args] != 1} {
        error "sta_unsuppress_message: expected one argument, a list of message ids"
    }
    set ids [lindex $args 0]
    foreach id $ids { sta::_check sta_unsuppress_message [sta_check_message_id_cmd $id] }
    foreach id $ids { sta::_check sta_unsuppress_message [sta_unsuppress_message_cmd $id] }
    return
}
register_command_help sta_unsuppress_message \
    "sta_unsuppress_message \[-help\] ids" \
    "Prints the messages with these ids again, after sta_suppress_message." \
    {
        {<ids> {type str required 1 description {A list of message ids}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_set_message_limit {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_set_message_limit \[-help\] \[-id id\] limit - Sets how many times a message is printed before it is only counted"
    }
    set id ""
    set rest {}
    for {set i 0} {$i < [llength $args]} {incr i} {
        set arg [lindex $args $i]
        if {$arg eq "-id"} {
            if {[incr i] >= [llength $args]} { error "sta_set_message_limit: -id needs a value" }
            set id [lindex $args $i]
        } elseif {[string match -* $arg] && ![string is integer -strict $arg]} {
            error "sta_set_message_limit: unknown option $arg"
        } else {
            lappend rest $arg
        }
    }
    if {[llength $rest] != 1 || ![string is integer -strict [lindex $rest 0]]} {
        error "sta_set_message_limit: expected one integer limit"
    }
    sta::_check sta_set_message_limit [sta_set_message_limit_cmd $id [lindex $rest 0]]
    return
}
register_command_help sta_set_message_limit \
    "sta_set_message_limit \[-help\] \[-id id\] limit" \
    "Sets how many times a message is printed before further ones are only counted: for one id with -id, else for every id without its own limit (default 100)." \
    {
        {-id {type str required 0 description {The message id the limit is for}}}
        {<limit> {type int required 1 description {How many to print (0 or more)}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_report_messages {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_report_messages \[-help\] - Prints how many times each message id occurred"
    }
    if {[llength $args] != 0} {
        error "sta_report_messages: unexpected arguments: $args"
    }
    puts -nonewline [sta_report_messages_cmd]
    return
}
register_command_help sta_report_messages \
    "sta_report_messages \[-help\]" \
    "Prints each message id that has occurred: its severity, how many times it occurred and was printed, and its first text." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_set_option {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_set_option \[-help\] option value - Sets an analysis option (a field of sta_analysis:sta)"
    }
    if {[llength $args] != 2} {
        error "sta_set_option: expected an option and its value"
    }
    lassign $args name value
    sta::_check sta_set_option [sta_set_option_cmd $name $value]
    return
}
register_command_help sta_set_option \
    "sta_set_option \[-help\] option value" \
    "Sets an analysis option: a field of the one StaAnalysis object, sta_analysis:sta, which the first call makes. Options are saved with the design and undoable. Read them with report_properties sta_analysis:sta. Docs: COMMANDS.md lists every option, its default and its values." \
    {
        {<option> {type str required 1 description {The option's name, such as si_enabled}}}
        {<value> {type str required 1 description {Its value: true/false, a number, a choice in lower case, or a time in user units}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc sta_read_liberty {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "sta_read_liberty \[-help\] files... - Reads Liberty libraries"
    }
    if {[llength $args] == 0} {
        error "sta_read_liberty: expected one or more Liberty files"
    }
    sta::_check sta_read_liberty [sta_read_liberty_cmd $args]
    return [sta_last_result_cmd]
}
register_command_help sta_read_liberty \
    "sta_read_liberty \[-help\] files..." \
    "Reads Liberty libraries (.lib, or .lib.gz) into StaLibrary objects and their cells, pins, arcs and tables, and returns their sta_library tokens. Libraries are read again each session: they aren't saved with the design or undoable; delete_sta_library removes one. Every file is read before anything is made, so an error in one reads none. Browse them with get_sta_lib_cells, get_sta_lib_pins and get_properties. Docs: OBJECTS.md." \
    {
        {<files> {type str required 1 description {Liberty files}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }
