# sta command reference

Every `sta_*` Tcl command, grouped as in plan §5.15. Each pull request that adds or
changes a command updates its entry here (a test in STA-142 compares this file with
`help`). Objects are read and edited with Layout Engine's generated commands
(`get_sta_<type>s`, `create_sta_<type>`, `update_sta_<type>`, `delete_sta_<type>s`,
`get_properties`, `report_properties`); those are documented in `OBJECTS.md`.

Times, capacitances and other physical values are in the user units (plan §4.2);
lengths are in microns.

## Setup

### sta_reset

```
sta_reset [-help]
```

Discards the session's timing engine (compiled inputs, timing results and caches)
and starts an empty one. Database objects are not changed, so the next query
compiles everything from them again. Returns nothing.
