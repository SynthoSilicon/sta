---
paths:
  - "sta/src/report/**"
  - "sta/tests/unit/report_test.cpp"
  - "sta/tests/data/reports/**"
---

# Text reports

Reports (STA-070, plan §5.13): `src/report/<name>.cpp` returns a report's text; its Tcl proc
prints or writes it with `sta::_put_report` (`-file`, `-append`). Build it from
`formatter.hpp`: `Header`, `Table`, and `number()`, which never prints "-0.000".
- Options go through `sdc::ArgSpec` in C++, so abbreviations and errors are the same as in SDC.
- Units: `model::shown_unit(quantity, mode, view.user_units())`, for limits the user gives too.
- Refuse what STA can't honour yet (`STA-RPT-002`; the `later` table in `timing.cpp`): never
  ignore it. The issue that brings it takes it out of the table.
- `Incr` and `Path` must add up line by line (`ReportTiming.IncrementsAddUp`): a new kind of
  line in a path report carries both.
- Golden files are `tests/data/reports/*.rpt`, from the list in `report_test.cpp`. After a
  change, write them with the disabled test `WriteGoldenReports` and read the diff.
- `src/report/version.hpp` has STA's version for the header; a test compares it with
  `le_extension.toml`.
