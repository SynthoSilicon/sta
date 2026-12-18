# sta database objects

Every STA object is a Layout Engine database object (plan §3.5), so Layout
Engine's generated commands work on it: `get_sta_<type>s` (name patterns, `-of`,
`-filter`), `get_properties` (with chained paths such as `.points.pin`),
`report_properties`, and, where a class allows them, `create_sta_<type>`,
`update_sta_<type>` and `delete_sta_<type>`. Each pull request that adds or
changes a class or field updates its entry here.

Times, capacitances and other physical values read and filter in the session's
user units (`report_units`, `set_user_units`); they are stored in SI.

## What is saved

| Kind | Saved by `write_db` | Undo | Classes |
|---|---|---|---|
| Inputs | yes | yes | `StaAnalysis` |
| Imported data | no: read again with `sta_read_liberty` | no | (none yet) |
| Results | no: recomputed by `sta_update_timing` | no | (none yet) |

STA makes no object until you do, so a design saved without setting anything up
for timing holds no STA object and opens in a build without STA.

## Options

### StaAnalysis

The analysis options: one object, `sta_analysis:sta`, made by the first
`sta_set_option`. Until then every option has its default. Saved, undoable.

| Commands | |
|---|---|
| `sta_set_option option value` | Sets one option, making the object first if needed |
| `get_sta_analyses` | `sta_analysis:sta`, or nothing before the first `sta_set_option` |
| `update_sta_analysis sta_analysis:sta -<option> value` | Sets options, with the same checks (`STA-API-005`) |
| `delete_sta_analysis sta_analysis:sta` | Puts every option back to its default |
| `report_properties sta_analysis:sta` | Lists every option |

There is no `create_sta_analysis`.

| Field | Type | |
|---|---|---|
| `name` | string | Always `sta` |
| `top` | Design | The design being timed (set by `sta_link`); empty until then |
| every option | | One field per option in `COMMANDS.md` (`sta_set_option`), with the same name, default and range. Choices read in upper case (`NLDM`, `SAME_TRANSITION`); `sta_set_option` takes any case. `crpr_refine_threshold` is a time. |
