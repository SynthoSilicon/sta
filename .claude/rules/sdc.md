---
paths:
  - "sta/src/sdc/**"
  - "sta/tests/unit/sdc_*"
---

# SDC

SDC framework (STA-030, plan §5.4.1): `sdc::CommandTable` (`src/sdc/`) maps
each name to an `ArgSpec` and a handler run in an `SdcContext` (the mode, a
`WriteView` joining the command's undo step, the linked netlist, messages,
`file:line`); `sdc::exec(table, context, cmdline)` runs one command with no Tcl,
as the tests do. `sdc_commands()` is the table every group registers into (add
`register_<group>(table)` there). Only SDC's commands and options go in it:
`tests/unit/sdc_only_test.cpp` compares it with a fixed list. `sdc::parse` takes flags by unique prefix and
converts unit values to SI with the mode's units. Tcl: each mode has an
interpreter `sta_sdc_<mode>` whose commands are aliases of
`::sta::_sdc_dispatch`, which records `file:line` from the child's frames and
calls `sta_sdc_exec_cmd`; `sta_read_sdc` is registered, so it is one undo step
and rolls back on error. A constraint class is made with `constraint_class()` in
`schema_ext.py` (`mode` parent, `source`, `sequence`, no Tcl create), joins
`incremental::is_constraint_class`, takes `context.next_sequence()` and gets an
update check.

SDC objects (STA-031, plan §5.4.3): `src/sdc/objects.hpp`. A constraint
command takes its object arguments with `sdc::objects(context, words, KindSet{...})`
(tokens or implicit names, in the plan's lookup order) and gets `ObjectRef`s
(indices into the linked netlist and compiled libraries; a net is a segment:
`a` the flat net, `b` the segment). `token`/`resolve` convert to and from LE
tokens. Tests without Tcl substitute nested `[get_*]` themselves
(`tests/unit/sdc_fixture.hpp`), and delete constraints with its `STA_DELETE`.

SDC clocks (STA-032): constraint commands follow `src/sdc/clocks.cpp`: take
objects with `take()`/`objects()`, fill the class's target fields with
`set_targets(data, targets(...))`, `stamp()` it (mode, source, sequence), and
create it with `STA_PUT(snake, list, data, same)` (`src/sdc/constraint_util.hpp`),
which first deletes the mode's objects `same` says it supersedes, or
`STA_PUT_SPLIT` for a class with `rf`/`min_max`, which replaces only the cases the
new setting covers. A class whose overlapping constraints would add up in timing but mustn't uses
`STA_PUT_EACH`, which replaces object by object (its `same` compares only options);
with the other two, readers must let the later one win on each object. `objects`
names a constraint's references in the order of its fields (`each_target_field`). Unit tests use `tests/unit/sdc_fixture.hpp` (`SdcFixture`,
`STA_ALL(f, snake, list)`). Checks that `update_sta_*` must share go in
`src/model/constraints.cpp`; a new constraint class also goes in
`incremental::is_constraint_class`.

SDC exceptions (STA-034): `StaException` with `StaExceptionPoint` children (made
after the exception, `d.exception = id`); `sdc::point_sets` reads the point options in
order (`ParsedArgs::all_of`), and `sdc::overrides`/`shape` (`src/sdc/exceptions.hpp`)
are the priority rule, which `search::Exceptions` applies.

SDC writer and compiled constraints (STA-036): a new constraint class needs a writer in
`src/sdc/writer.cpp` (the round-trip test lists one command per class: add yours), a
line in `CompiledSdc::compile`'s list and `compile_object`, and a scope in
`incremental::invalidation`. Get a mode's compiled constraints with
`engine->compiled_sdc(view, mode)`.
