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

No messages are defined yet.
