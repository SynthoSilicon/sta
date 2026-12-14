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

## Messages

Every diagnostic has an id `STA-<AREA>-<nnn>` (see `MESSAGES.md`). Each id is
printed at most its limit times (100 by default); further ones are only counted.

### sta_suppress_message

```
sta_suppress_message [-help] ids
```

Stops printing the messages with these ids. They are still counted. Every id is
checked before any is suppressed.

### sta_unsuppress_message

```
sta_unsuppress_message [-help] ids
```

Prints the messages with these ids again.

### sta_set_message_limit

```
sta_set_message_limit [-help] [-id id] limit
```

Sets how many times a message is printed before further ones are only counted:
for one id with `-id`, otherwise for every id that has no limit of its own.
`0` prints none.

### sta_report_messages

```
sta_report_messages [-help]
```

Prints each message id that has occurred, with its severity, how many times it
occurred and was printed, and its first text (marked `(suppressed)` if it is).
