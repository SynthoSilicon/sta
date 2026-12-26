proc slack_history {args} {
    set usage "slack_history \[-help\] \[-start\] - Returns the worst setup slack in ns after each timing update since -start"
    if {[lsearch -exact $args "-help"] >= 0} { return $usage }
    if {$args eq "-start"} {
        if {[slack_history_start_cmd]} { error "slack_history: [slack_history_text_cmd]" }
        return
    }
    if {$args ne ""} { error $usage }
    return [slack_history_get_cmd]
}
register_command_help slack_history \
    "slack_history \[-help\] \[-start\]" \
    "Returns the worst setup slack in ns after each timing update since -start." \
    {
        {-start {type flag required 0 description {Start keeping them}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc slack_history_worst {args} {
    set usage "slack_history_worst \[-help\] \[count\] - Returns the endpoints with the least setup slack, each with that in ns"
    if {[lsearch -exact $args "-help"] >= 0} { return $usage }
    if {[llength $args] > 1 || ![string is digit [lindex $args 0]]} { error $usage }
    if {[slack_history_worst_cmd [expr {$args eq "" ? 10 : [lindex $args 0]}]]} { error "slack_history_worst: [slack_history_text_cmd]" }
    return [slack_history_text_cmd]
}
register_command_help slack_history_worst \
    "slack_history_worst \[-help\] \[count\]" \
    "Returns the endpoints with the least setup slack, each followed by that slack in ns." \
    {
        {<count> {type int required 0 description {How many (default: 10)}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }
