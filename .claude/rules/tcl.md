---
paths:
  - "sta/tcl/**"
  - "sta/tests/tcl/**"
---

# Tcl layer and messages

Tcl layer: SWIG functions returning `int` return 0 or 1 and record the
reason with `sta::tcl::error()` (`tcl/sta_tcl_common.hpp`); the proc calls
`sta::_check <command> [..._cmd ...]`, which raises it as a Tcl error.
Returned strings go through `sta::tcl::result()`. Positional arguments are
documented in `register_command_help` as `{<name> {type ...}}`.

Messages: with no sink, `MessageLog` keeps printed lines; a command that
reports messages calls `sta::_print_messages` (which prints
`sta_take_output_cmd`) after its SWIG call and before `sta::_check`, so warnings
appear even when it fails.
