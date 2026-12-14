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
