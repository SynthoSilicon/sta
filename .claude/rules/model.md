---
paths:
  - "sta/schema_ext.py"
  - "sta/src/model/**"
  - "sta/src/incremental/**"
  - "sta/docs/OBJECTS.md"
  - "sta/tests/unit/{analysis,scenario}_test.cpp"
---

# Database classes, options and scenarios

Database classes (STA-006, plan §3.5, §4.4): `schema_ext.py` makes every class
through its kind's helper, which decides whether it is saved and undoable:
`input_class` (saved, undoable: options, corners, modes, scenarios, SDC and UPF
constraints), `imported_class` (data read from files: session-only, not undoable) and
`result_class` (session-only, not undoable, no Tcl create/update). The build
fails on a class made otherwise. To add a class:
- Name it so no generated command reads like an STA command (§4.9; the
  `model_test.tcl` check runs over every command). Generated deletes are
  singular (`delete_sta_clock`); set `tcl_plural` when `get_<plural>` would
  be wrong (`sta_analyses`).
- A saved class can't reference a session-only one: name libraries and
  library objects by name and match them when inputs are compiled. Occurrence
  references and reference lists are saved (layout_engine #438); one through a
  deleted Instance is saved unset, so keep the token text too and warn when it
  no longer resolves.
- Give every field an `example` that differs from its default, and a `default=`
  where one applies: the generated `<Type>Data` starts with it and
  `create_<type>` gives it to an omitted flag. Use `is_optional=True` only when
  "not set" means something no value does (a corner's `voltage`: the libraries'
  own); read those with `value_or`.
- Register create/update checks in `model::register_checks` (they guard Tcl
  and C++ alike) and tell the change tracker which kind of input changed
  (`ChangeTracker::note`, like `options_changed`).
- A `result_class` goes in `incremental::result_classes` too (`change_tracker.hpp`): writing results
  must not make timing out of date.
- Document it in `docs/OBJECTS.md`.
- A change to a saved class: until sta's first release, delete
  `schema_history/0.1.0.json`, rebuild to re-record it, and rewrite the golden
  files (`sta_tests --gtest_also_run_disabled_tests
  --gtest_filter='*WriteGolden*'`, into `tests/data/led/0.1.0/`). After the
  first release: bump `VERSION`, `le makemigration sta`, and add a golden file
  for the new version.

Options (STA-006): `model::options(root)` gives the session's options (the
defaults when no `StaAnalysis` exists; STA makes no object until the user
does, so saved designs only need STA when they hold STA inputs).
`model::set_option(view, name, text)` parses and checks one, making the
object on first use. Add an option as a field in `schema_ext.py`'s
`_analysis()` and a row in `analysis.cpp`'s `make_table()`, then document it in
`COMMANDS.md`.

Scenarios (STA-040): `src/model/scenario.hpp`. Code that times calls
`model::ensure_scenarios(view)` first (it makes the `default` mode, corner and
scenario when none exist) and loops over `model::active_scenarios(root)`; a corner's
cells come from `engine->corner_binding(view, corner, late)`. A corner names its
libraries (`corner_libraries`), since libraries aren't saved. StaMode and
StaScenario have `has_current_access`: `current_sta_mode` scopes every generated
constraint get without `-of` (nothing when no mode is current) and short tokens
(`sta_clock:CLK`), so STA's own code and tests name the mode (`-of sta_mode:m`);
STA never sets the current mode itself.
