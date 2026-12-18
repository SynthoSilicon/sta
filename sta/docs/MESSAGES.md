# sta messages

Every diagnostic STA prints has an id `STA-<AREA>-<nnn>` and a severity, and is
listed here with what it means and what to do about it (plan §4.5). Each pull request
that adds a message adds its entry.

| Area | Component |
|---|---|
| `LIB` | Liberty |
| `LNK` | Linking the netlist |
| `GRF` | Timing graph |
| `SDC` | SDC constraints |
| `UPF` | UPF power intent |
| `PAR` | Parasitics |
| `DLY` | Delay calculation |
| `SRC` | Search: clocks, arrivals, checks |
| `VAR` | Variation: derates, AOCV, POCV/LVF |
| `SI` | Crosstalk and glitch |
| `INC` | Incremental updates |
| `RPT` | Reports |
| `SPC` | SPICE correlation |
| `API` | C++ API |

Lines are printed as `[STA-SDC-012] Warning: text`, or with a source as
`top.sdc:7: [STA-SDC-012] Warning: text`.

## API: general

| Id | Severity | Meaning | What to do |
|---|---|---|---|
| `STA-API-001` | error | A unit (such as `1ns`, `1pf`, `1kohm`) isn't one of the quantity's units. | Use an SI prefix (`f p n u m k M`) and the quantity's symbol (`s`, `F`, `ohm`, `V`, `A`, `W`). |
| `STA-API-002` | error | A `-regexp` pattern isn't a valid regular expression. | Fix the pattern (ECMAScript syntax; it must match the whole name). |
| `STA-API-003` | error | A Tcl list is malformed: an unmatched brace or quote, or text right after a closing brace or quote. | Fix the quoting of the list. |
| `STA-API-004` | error | `sta_set_option` was given an option it doesn't have. | Use one of the options listed in `COMMANDS.md` (`report_properties sta_analysis:sta` shows them once one is set). |
| `STA-API-005` | error | An option's value is of the wrong kind or out of its range, from `sta_set_option` or `update_sta_analysis`. | Give a value of the kind and range listed in `COMMANDS.md`. |

## LIB: Liberty

| Id | Severity | Meaning | What to do |
|---|---|---|---|
| `STA-LIB-001` | error | A syntax error: a missing value, a missing `:` or `(`, an unexpected token, an unbalanced `}`, or the end of the file inside a group. The parser skips to the next `;` or `}` and goes on. | Fix the file at the line given. |
| `STA-LIB-002` | error | A string or `/* */` comment isn't closed before the end of the file. | Close it; the line given is where it starts. |
| `STA-LIB-003` | error | A Liberty file can't be read (missing, not a regular file, or a `.gz` file in a build without zlib). | Check the path. |
| `STA-LIB-004` | error | Parsing stopped after too many errors (100). | Fix the first errors; later ones are often caused by them. |
| `STA-LIB-005` | error | An `include_file` can't be followed: wrong argument count, a file that can't be read (paths are relative to the including file), or nesting deeper than 16. | Fix the path or the nesting. |
| `STA-LIB-006` | error | `define` doesn't have 3 arguments, or `define_group` doesn't have 2. | Fix the definition. |
