---
paths:
  - "sta/src/report/**"
  - "sta/src/results/**"
  - "sta/tests/unit/{report_paths,limits,pulses,audit,snapshot,failures,clock_reports,constraint_reports}_test.cpp"
  - "sta/tests/data/paths/**"
---

# Text reports

Reports (STA-070, plan §5.13): `src/report/<name>.cpp` returns a report's text; its Tcl proc
prints or writes it with `sta::_put_report` (`-file`, `-append`). Build it from
`table.hpp`: `Table`, with names in the last column, and `number()`, which never prints "-0.000".
- `common.hpp` has what every report needs: the header, `-scenarios`, `-count`, `-digits`, lists of names (`chosen`),
  and each pin's worst scenario (`keep_worst`).
- Layouts, wording and option names are our own: don't follow another timer's report.
  The same goes for result classes and their fields (`StaPath`, `start`, `steps`): scripts read them.
- Options go through `sdc::ArgSpec` in C++, so abbreviations and errors are the same as in SDC.
  One that needs what STA can't do yet isn't there: never accept and ignore it.
- `request.hpp`: what the reports on clocks, constraints and nets share. `report_fixture.hpp` reads reports in tests.
- Units: `model::shown_unit(quantity, mode, view.user_units())`, for limits the user gives too.
- Amounts add up (`ReportPaths.AmountsAddUp`): in `sta_paths` each `Total` is the one before plus
  the row's delays, and the lines under `Slack` give the slack. What changes the slack needs a line there.
- `sta_paths` reports every kind of timing check when no `-check` is given, each in its own list, so that
  nobody can miss one: a new kind goes into `kind_names` in `path_names.hpp` and into the test `EveryKindOfCheck`.
- `sta_paths -stored` prints database objects (`src/results/stored_path.hpp`) with the same printer. A
  new value in a path's report needs a field in `StaPath`, `StaClockCheck` or `StaPathStep`, both ways in
  `stored_path.cpp`, and a row in `OBJECTS.md`; a printer takes names from `PathNames`, never the netlist.
- Failing glitches are stored by `src/results/stored_glitch.cpp`, from the same `Engine::glitches()` as `sta_glitches`.
- Reference reports are `tests/data/paths/*.rpt`, from the list in `report_paths_test.cpp`. After a
  change, write them with the disabled test `WriteReferenceReports` and read the diff.
- `src/report/version.hpp` has STA's version for a report's first lines; a test compares it with
  `le_extension.toml`.
