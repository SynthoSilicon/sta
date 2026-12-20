# AGENTS.md

Instructions for AI coding agents working on `sta`, a Layout Engine
extension. `CLAUDE.md` points here.

<!-- le:sdk 0.3.1 begin -->
## Layout Engine extension SDK (Layout Engine 0.3.1)

`le` writes this section, between the `le:sdk` markers, and rewrites it
when the project moves to another Layout Engine version. Don't edit it:
put what you learn about this extension under "This extension" at the end,
which `le` never touches.

### What this is

Layout Engine is a C++23 EDA layout tool: it reads LEF/DEF and
SystemVerilog into an in-memory database, draws it in a Dear ImGui window
and edits it from a Tcl shell, `le_shell`. An extension adds its own C++,
database classes, Tcl commands, GUI, design-view overlays and data files,
kept in its own directory and built into Layout Engine: there is no
binary plugin interface.

- **Script extension:** Tcl procs and data files only; needs no compiler.
- **Compiled extension:** C++ too. Its manifest's `[contents]` has `cmake`
  (and `schema` if it adds database classes). Without `schema` it builds
  against a release's prebuilt SDK: only the extensions compile, then
  `le_shell` relinks. With `schema` Layout Engine is rebuilt from source
  with it, which takes far longer: add database classes only when the
  task needs data saved in the design.

This SDK supports every feature below in every extension, whatever it
started from. Add what the task needs.

### Before changing anything

1. Read `le_extension.toml`: the name, prefix, versions, and in
   `[contents]` what the extension has (`cmake`, `schema`, `migrations`,
   `tcl_procs`, `tcl_tests`, `resources`). If there's a `cmake` file, read
   its `le_add_extension()` call for the C++, Tcl and GUI sources.
2. Read the existing sources and tests before adding to them, and follow
   their patterns.
3. Read the full SDK reference's section for the feature you're adding
   (below). Don't guess an API: check the header.

### References

- **The full SDK reference:** `docs/EXTENSION_SDK.md` for Layout Engine
  0.3.1. It's in the project's Layout Engine: the `[layout_engine]`
  `path` in `le_project.toml`, `.le/src/layout_engine/` when it's built
  from GitHub, or `.le/sdk/` when the project builds on the prebuilt SDK
  (whose headers are under `.le/sdk/include/`, the same paths as below).
  Online:
  https://github.com/SynthoSilicon/layout_engine/blob/v0.3.1/docs/EXTENSION_SDK.md
- **The public headers**, in that source's `src/extension/le/`:
  `extension.hpp` (registry, `ExtensionContext`, views),
  `extension_tcl.hpp`, `extension_gui.hpp`, `extension_overlay.hpp`; and
  `src/api/views.hpp` for every `ReadView`/`WriteView` member. Only what
  the reference's "What's public" lists is the SDK; anything else in
  Layout Engine can change in any release.
- **Working examples of every feature:**
  `le new-extension sta_example --template full --directory <a scratch directory>`
  writes an extension with one of everything, each part explained in
  comments: a database class drawn in the layout, undoable edits, Tcl
  commands, a GUI window, menu item, toolbar button, shortcut, settings,
  a mode with its own icon, an overlay, a mutation listener, a resource, and C++ and Tcl tests. Copy
  its patterns, renamed to `sta`/`Sta`; never add the scratch copy
  to the project.
- **Tcl commands:** `help` and `man <command>` in `le_shell`, and
  `docs/TCL_COMMANDS.md` beside the SDK reference.

### Commands

`le` works in a project: a directory whose `le_project.toml` names a
Layout Engine and its extensions. Run these there, with this extension
added (`le add sta --path <this directory>`).

| Command | Does |
|---|---|
| `le test sta` | Builds what changed, then runs this extension's C++, generated and Tcl tests. Run it after every change. |
| `le shell` | Rebuilds if anything changed, then runs `le_shell` with the extension loaded. |
| `le makemigration sta --name <what_changed>` | Drafts the next schema migration (see Database classes). Add `--non-interactive` to leave renames as TODOs instead of asking. |
| `le check <file.led>` | Whether a saved design opens with this build. |
| `le doctor` | What this machine lacks to build the project. |

The build tree is `.le/build` (`compile_commands.json` is there). With no
project yet: `le init --layout-engine-path <a Layout Engine checkout>`
(or plain `le init` for a signed Layout Engine release), then `le add`.

### Rules

- **Names.** Every database class, purpose name and label starts with the
  prefix (`StaMarker`, `STA_MARKER`, `staMarker`); every Tcl command
  starts with its snake_case form (`sta_...`). C++ symbols, targets and the
  install directory use the name: `le_ext_sta_register`,
  `sta_core`, `ext/sta/`. Never redefine a Layout Engine command.
- **State** lives in `ExtensionContext::data<T>()` (per session, per
  extension and type), never in globals or statics: `le_shell` and the
  `le_tcl` module each link their own copy of the extension. State that
  more than one thread uses (overlays on the render thread, GUI callbacks
  on the GUI thread, Tcl commands, settings and listeners on the console
  thread) goes through `with_data<T>()` everywhere.
- **Edits** go through a `WriteView`'s generated `create_<type>`,
  `update_<type>` and `delete_<type>` (validated, recorded for undo,
  reported to listeners) inside `ctx.write(label)` or
  `ctx.transaction(label)`, one undo step per user action. Call
  `view.fail()` when the operation fails: its edits roll back.
  `unrecorded_root()` is for bulk imports only (not validated, not
  undoable).
- **Locks.** A view holds the session lock. Never open a second view, or
  call `ctx.current_*()`, `ctx.write(label)` or `ctx.transaction()`, while
  one is open on the same thread: it deadlocks (a debug build aborts). Use
  the open view's members, and keep views short.
- **Errors** are values: `std::expected<T, std::string>`, `std::optional`
  or a null pointer from a lookup (`root.get_<type>(id)` returns `T*`). Don't
  throw for expected failures.
- **Units.** The database stores lengths in dbu. Convert with
  `view.units()` (`to_dbu`, `to_um`; an error until a Technology is read),
  and build shapes in microns with `view.build_shape(owner)`. Tcl commands
  take lengths in microns. Fields of type `time`, `capacitance`,
  `resistance`, `voltage`, `current`, `power` and `frequency` are SI
  doubles in C++ (and in a field's `example`), but Tcl, `-filter` and
  `get_properties` use the session's user units (ns, pF, kohm, V, mA, mW,
  MHz by default; `view.set_user_units`, Tcl `set_user_units`,
  `report_units`). They must be on a pooled class; a list of one (also a
  `shared_array`) converts every element.
- **Bool fields in `-filter`** compare with `== true` or `== false`
  (`1`/`0`, any case; another literal or operator is an error), or stand
  alone: `{.flag}` means `== true`, `{!.flag}` the opposite. Through a
  list, `.pins.flag` holds if any pin's does, so `!.pins.flag` means no
  pin's does. `get_properties` prints them as `1`/`0`.
- **Unset optional fields** read as `{}` in `get_properties`, not 0,
  and in `-filter` equal only `{}` (`.load == {}`; `!=` a value matches
  them, `<`/`>` never do). In C++ their `PropertyValue` is
  `Type::NONE` (`has_value()` is false). `update_<type> -<field> {}`
  unsets one (C++: `<Type>Changes{.clear_<field> = true}`).
- **Core classes are read-only to an extension.** To attach data to a
  Layer, Net, Placement and so on, make a class of your own with `parent=`
  on theirs.
  Parasitics live in the core `RcCorner` and `NetParasitics` classes
  (Layout Engine's `docs/PARASITICS.md`), which extractors write and
  timers read: don't define your own. Build one with `<le/parasitics.hpp>`'s
  `le::ext::ParasiticsBuilder` (`add_node`, `add_pin`/`add_port`,
  `add_resistor`, `add_capacitor`, `add_coupling`, then `create(view, ...)`
  or `data(...)` for a batch).
- **Compile options.** Every target compiles with `-Werror=return-type`.
  The core library (`CORE_SOURCES`) must not depend on Tcl or the GUI.
- **Tests** are written with the code they cover, not after, and
  `le test sta` passes before you finish.
- **The API version.** The register function's
  `static_assert(LE_EXTENSION_API_VERSION == N, ...)` and the manifest's
  `[compatibility] extension_api` must both be the version you write
  against; `layout_engine` in `[compatibility]` should cover the version
  you build with.

### Adding a feature

Each entry says what to add where; the full reference has the details.

**C++ (making a script extension compiled).** Add `cmake =
"le_extension.cmake"` to `[contents]` and a `le_extension.cmake` calling
`le_add_extension(sta CORE_SOURCES src/sta.cpp CORE_INCLUDE include
TESTS tests/sta_test.cpp)`, all paths inside this directory. A core
source defines `void le_ext_sta_register(le::ext::Registry &registry)`
with the `static_assert` above, and registers overlays, settings and
mutation listeners. Third-party libraries go in `LINK`. Public headers go under
`include/sta/`.

**Parallelism.** Use oneTBB (`#include <oneapi/tbb/parallel_for.h>`)
through `LINK le::tbb`, not your own threads: it is the TBB Layout Engine
runs on, so `set_max_concurrency` caps your loops too.

**Database classes.** `schema_ext.py` (`schema = "schema_ext.py"` in
`[contents]`) defines `VERSION = "0.1.0"` and `extend(schema)`, appending
`codegen.schema.Klass`es with `Field`s. Every field `create_<type>` takes
needs an `example` that differs from its default (the build fails
without). `default=` (a str, bool, number, physical quantity in SI or enum
value name; not on a `dbu` field) is what an omitted `create_<type>` flag
gives, and makes the flag optional; an `is_optional=True` field without
one is left unset, so read it with `value_or`. `index=True` on a `str` field makes it a name, unique in the
database and the object's Tcl id; with `unique_per_parent=True` too, it's
unique among its parent's children instead, and the id is `sta_item:NAME`
in the current Layout/Abstract/Schematic, else `sta_item:PARENT/NAME`
under any named parent (nesting: `sta_item:LIB/GROUP/NAME`).
`has_current_access=True` on a class gives it `current_<type>` and lets
its children's `sta_item:NAME` resolve within the current one (and their
`get_<type>s` default to its children); on a root-level class (no parent)
its own `get_<type>s` still lists every object. Each class gets `<Type>Id`/`<Type>Data`/
`<Type>Changes`, parent/child navigation, delete cascades, undo, `.led`
storage, the Properties panel, generated Tcl `get_`/`create_`/`update_`/
`delete_<type>` commands, and generated tests. `persistent=False` keeps a
class out of `.led` files (session only, no version bump). For imported
or computed data, `undoable=False` keeps a class out of undo history
(validated and reported to listeners, unlike `unrecorded_root()`; its
parents and children must match), `tcl_create`/`tcl_update`/`tcl_delete
= False` drop a generated Tcl command, `read_only=True` drops a field's
update flag, `registry.add_create_check<Data>`/`add_update_check`/
`add_delete_check` add your own validation, and
`view.create_<type>_batch(items)` makes many objects as one edit (one
`ChangeOp::BULK` change-log entry).
`shared_array=True` on a list of float/double/unsigned int/dbu (or a
physical quantity type) stores an
immutable, reference-counted `le::SharedArray<T>`: copies share it, a copy
kept after the view closes is safe to read without the lock and never
changes (an update stores a new array). Use it when many objects hold the
same values (a lookup table used by every cell), when code keeps the array
after its view closes, or for write-once, read-many data. Sharing, not
length, gives the gain: it isn't automatic, so build one
`le::SharedArray<T>` and pass that same value to every `create_<type>`
(each `std::vector` or Tcl list makes its own copy). Each object holding
its own array saves only ~8 bytes over a plain list and builds ~5% slower;
1M objects sharing 1000 tables of 32 doubles take 8 bytes each instead of
280 and copy 20x faster. Changing one element copies the whole array, so
keep plain lists for data edited element by element. After adding,
changing or removing a persistent class or field:
- before the version's snapshot is committed or released: delete
  `schema_history/<VERSION>.json` and rebuild to re-record it;
- after: bump `VERSION`, run `le makemigration`, review the migration in
  `migrations/`, rebuild, and commit `schema_ext.py`, the new
  `schema_history/` snapshot and the migration together. Add a golden
  `.led` file for the new version (the full template's
  `WriteGoldenFileForThisSchemaVersion` and
  `EverySchemaVersionsGoldenFileStillLoads` tests show how).

**Geometry, and drawing it.** A class owns Shapes with `Field(name="shapes",
type="Shape", is_list=True, is_child=True, owner=True)`; create them with
`view.build_shape(le::ShapeOwner::sta_marker(id))` or `create_shape
-sta_marker <token>`. Give a class with a `Layout` parent `render=Render(
purpose=Purpose(name="STA_MARKER", label="staMarker", description=...,
has_selectable_objects=True))` to draw its shapes in the Layout view on
its own Layers-panel row; `tiled=True` for many objects per layout,
`per_layer=True` to draw by layer, `label_field="name"`, and
`outline_color`/`fill_color`/`fill_pattern` for its look. A click selects
the object whole (`le::RenderedObject`); Edit mode's Move and Delete act
on it. `render=` needs no schema version bump.

**Tcl commands.** Three layers, all named `sta_...`:
1. C++ in `TCL_SOURCES`, taking and returning plain C types (`int`,
   `double`, `bool`, `const char *`) and status codes, never throwing; get
   the session with `le::ext::tcl_session()` (`<le/extension_tcl.hpp>`).
2. SWIG declarations in `TCL_SWIG` (`tcl/sta.i`).
3. A proc in a `tcl_procs` file that parses flags, calls the C++, raises
   Tcl errors, and right after its definition calls
   `register_command_help <name> <usage> <description> <options>`, which
   gives it `help`, `man`, completion, and all-or-nothing rollback when it
   fails.

Take objects as core-style tokens (`layer:M1`, `net:VDD`, `sta_marker:a`)
and resolve them with `view.resolve_token<le::NetId>(token)`. A netlist
token below the current Schematic names one placement (`pin:u2/u1/A`):
when that matters (timing, per-placement results), resolve it with
`view.resolve_occurrence_token(token)`, which also gives the
`le::Occurrence` (the Instances walked), and pass that occurrence to
`view.properties`/`view.property`/`view.format_token` so what it
references is named in the same placement. Netlist objects have a
`full_name` (`u2/u1/A`), filterable per placement
(`get_instances ** -filter {.full_name =~ */ICG*}`). To store a
per-placement reference, give the field `occurrence=True` (a netlist
class; stored as `le::OccurrenceOf<le::PinId>`, read back as the token it
was set with); `is_list=True` on a reference field stores a list of them
(Tcl takes a list of tokens). Both are `-filter`/property-path hops
(what a path reaches past one is named in the occurrence it stores:
`.pins.instance.full_name`) and `-of` axes (`get_sta_probes -of
pin:u2/u1/A`), and are saved in `.led` files. A command
SWIG can't express goes in `le_ext_sta_init_tcl(Tcl_Interp *)` with
`TCL_INIT`. A script extension writes only the proc layer, calling
existing Tcl commands.

**GUI.** `GUI_SOURCES` define `void le_ext_sta_register_gui(
le::ext::GuiRegistry &registry)`, drawing with Dear ImGui: `add_window`
(dock `LEFT`/`RIGHT`/`BOTTOM`/`CENTER`), `add_menu_item` (Extensions →
sta), `add_toolbar_button` (per interaction mode, with a `le::Icon`),
`add_key_binding` (keys Layout Engine uses are refused), `add_font`, and
`add_settings_panel`. An `ExtGuiContext` is valid for one call: `read()`
never waits (an invalid view while an edit runs, so draw from
`data<T>()`), and changes go through `ctx.run_tcl_command("sta_...")`, so
they're in the console history and one undo step.

**Computed properties.** A value that changes too often to store is
computed when read: `registry.add_property<le::InstanceId>({.name =
"sta_...", .unit, .description}, [](const le::ext::ReadView &view,
le::InstanceId id) -> le::ext::ComputedValue {...})` in the register
function. `get_properties`, `report_properties`, the Properties panel and
`-filter {.sta_... > 2}` show it (on the object itself, not after a hop).
Return `std::monostate{}` for no value. The name starts with `sta_` on a
class you don't own (refused otherwise). The getter runs on every read,
on the reading thread under its lock: only read, keep it cheap, and cache
expensive results in `data<T>()` (updated by a mutation listener).

**Modes.** An interactive tool (drag a region, click to place) is a mode:
`Registry::add_mode({.name = "sta_...", .description})` in the core sources
names it for `set_mode`/`get_mode`, and `GuiRegistry::add_mode` with the
same name adds its button in the mode column and `on_press`/`on_drag`/
`on_release`/`on_cancel`/`on_hover` handlers, each given a `ModeEvent`
(dbu and micron points, the press's start, `is_click`, modifiers), and a
`.cursor` (`ImGuiMouseCursor`; a handler changes it with
`context.set_cursor`/`reset_cursor`). While
it's current the core leaves the view's left button to you; edit through
`run_tcl_command`, preview through an overlay over `with_data<T>()`, and
land a Placement where core Move would with
`read().snap_placement(id, wanted)`.
Toolbar buttons and key bindings take `.mode = "sta_..."` to appear only
in it. Your own icons: `GUI_ICONS gui/icons.svg` in `le_extension.cmake`
(`<symbol id="cad-name">` paths, like the core sheet) generates
`sta/icons.hpp`; `sta::icons::icon(Icon::Name)` goes wherever an
icon is taken.

**Overlays.** `registry.add_overlay(draw)` from the core sources, with
`<le/extension_overlay.hpp>`: Blend2D drawing on the design view through
`OverlayContext` (`canvas()`, `to_pixel()` for every point, `scale()`,
`visible_area()`, `root()`). It runs on the render thread under a shared
lock on every mouse move: read only, quickly, no `read()`/`write()`. When
only your own state changed, call `request_redraw()` on an
`ExtensionContext` or `ExtGuiContext` to redraw.

**Settings.** `registry.add_settings({...})`: a format `version` and
`save`/`load` callbacks over `nlohmann::json`, kept in `settings.json`
under `"extensions": {"sta": ...}`; `load` gets the version it was
saved at, so migrate older ones there. Edit them in a
`GuiRegistry::add_settings_panel` section.

**Reacting to changes.** `registry.add_mutation_listener(fn)` is called
after every database change (Tcl, GUI, another extension, undo), with no
lock held: `event.changes` (`le::ChangeLogEntry`s) or `event.everything`.
Edits made in it join the change's undo step. With `event.replay` (undo
or redo), update only your `data<T>()` state; don't edit.

**Selection, the view, files and reports.** The views also select and
deselect, open and fit views, add rulers, read and write LEF/DEF/Verilog/
`.led` files, and create report tables (`le::ReportTable`, for the
Reports panel and CSV, session only) for a check's results.

**Resources.** Data files listed in `resources` install under
`ext/sta/` in a bundle, at the same relative paths.

**Dependencies.** Another extension goes in `[dependencies]` with a
version constraint; it loads first and must be in the same project. Its
core library is linked into yours for you (no `LINK`): include its public
headers (`#include <dep_ext/...>`, from its `CORE_INCLUDE`) and call its
C++ API. Reach its per-session state with `ctx.other("dep_ext")` (an
`std::expected` context on the same session: `->with_data<T>(...)`),
preferably through that API; its thread rules for that state still apply.
Two extensions can't depend on each other.

### Tests

- C++: GoogleTest in `TESTS`, built as `sta_tests` and reported as
  `sta.<Suite>.<Test>`. Make sessions with `le::Session`, call
  `le::ext::register_all()` before testing anything registered, and use
  `le::ext::ExtensionContext(session.handle(), "sta")`.
- Generated: database classes get `sta_generated_tests` from their
  fields' examples (create/delete/undo/redo, and each field's update).
- Tcl: each `tcl_tests` script runs through `le_shell` with every
  extension loaded; it passes if it finishes and fails on an error.
- Scratch files must be unique to the test process (put the process id in
  the name): tests run in parallel, and other builds may run them at the
  same time.
<!-- le:sdk end -->

## This extension

What it's for, its own conventions, and decisions worth remembering, for
the next agent. `le` never changes this section.

`sta` is a static timing analysis engine: Liberty (NLDM, CCS, LVF), SDC,
concurrent scenarios, OCV/AOCV/POCV, crosstalk and glitch, UPF multi-voltage,
incremental updates, a C++ API for other extensions, text reports and SPICE
correlation.

**The plan is `plans/PLAN.md`; read it first.** Work one GitHub issue per
branch (`<issue-number>-<slug>`) and pull request, in the order of its §10.2.
Each issue names the plan sections it implements. If the code has to differ
from the plan, change the plan in the same pull request.

Conventions (plan §4), in short:
- **Layout** (§3.2): public API only in `include/sta/`; private code in
  `src/<module>/`, included as `"<module>/<file>.hpp"` (`src/` is on the
  include path); SWIG C functions in `tcl/sta_tcl_<module>.cpp`, procs in
  `tcl/*.tcl`; C++ tests in `tests/unit/`, Tcl tests in `tests/tcl/`, test data
  in `tests/data/`. List every new source in `le_extension.cmake` and every
  new Tcl file in `le_extension.toml`: nothing is globbed.
- **Code** (§4.1): C++23, namespace `sta` with a sub-namespace per module;
  errors as `std::expected<T, sta::Error>`; no exceptions across module
  boundaries; `-Wall -Wextra` clean (LE's headers are system headers).
- **State** (§3.3): the session's `sta::Engine` lives in
  `with_data<sta::SessionHolder>()`; get it with `sta::engine(ctx)` (creates)
  or `sta::existing_engine(ctx)` (may be null). The mutation listener in
  `src/sta.cpp` only records changes in the engine's `ChangeTracker`; timing
  updates lazily. `sta_reset` replaces the engine.
- **Units** (§4.2): SI internally, user units in Tcl.
- **Parallelism** (§4.3): only through `src/util/parallel.hpp`, deterministic
  for any thread count.
- **Persistence** (§4.4): the user's inputs (options, corners, modes,
  scenarios, constraints, power intent) are saved by `write_db`; libraries and
  everything STA computes are not. Each class's kind decides it (see Database
  classes below).
- **Messages** (§4.5): ids `STA-<AREA>-<nnn>`, each listed in
  `docs/MESSAGES.md`.
- **Tcl** (§4.9): STA's commands never start with `sta_get_` or
  `sta_create_`, and never reuse a generated command's words in another order.
  Every new or changed command gets an entry in `docs/COMMANDS.md`.
- **Files** (§4.9): a file STA writes for itself (voltage models, SPICE
  manifests and results, SDC) is a Tcl script of STA commands, read back with
  `source`; never JSON or a private format. Industry formats (Liberty, SDF, SPEF,
  SPICE decks) stay as they are.
- **Tests** (§4.7): written with the code. Scratch files carry the process id.
- **Licensing** (§0): OpenSTA is GPL; never copy or paraphrase its code.
- **Format sources** (§0): public specifications, open standards, open-source
  tools and papers only; never NDA- or tool-licence material, never copied spec
  text or examples, no third-party sample files without a redistribution
  licence. Record each source and its terms.

Utilities (STA-003) in `src/util/`; use them rather than writing new ones:
`error.hpp` (`sta::Error`, `Result<T>`, `fail(id, text)`), `units.hpp`
(`Quantity`, `parse_unit`, `UserUnits`), `messages.hpp` (`MessageLog`, the
engine's is `engine->messages()`), `intern.hpp` (`StringPool`), `match.hpp`
(Tcl globs and anchored regexps), `tcl_list.hpp` (split/join Tcl lists
without Tcl, matching real Tcl's canonical form) and `interpolate.hpp`
(Liberty-style table lookup with linear extrapolation).

Parallel work (STA-004) goes through the engine's `util::Executor`
(`engine->executor()`): `parallel_for(n, grain, fn(begin, end))`,
`parallel_invoke`, `reduce` (deterministic), `TaskGroup` and `ThreadLocal`.
Chunks depend only on `n` and `grain`, so keep any floating-point
accumulation per chunk and combine with `reduce`. The backend is chosen by
the `STA_PARALLEL` CMake cache variable (`auto`, `tbb`, `threads`, `serial`);
`auto` is `tbb` when Layout Engine provides `le::tbb` (LE-1, which the pinned
Layout Engine does), else `threads`. After
changing parallel code, run the parallel tests under each backend:
`cmake -DSTA_PARALLEL=<backend> .le/build`, then build `sta_tests` and run
`ctest -R sta.Parallel --repeat until-fail:10`, and set it back to `auto`.

Database classes (STA-006, plan §3.5, §4.4): `schema_ext.py` makes every class
through its kind's helper, which decides whether it is saved and undoable:
`input_class` (saved, undoable: options, corners, modes, scenarios, SDC and UPF
constraints), `imported_class` (Liberty: session-only, not undoable) and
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

Tcl layer: SWIG functions returning `int` return 0 or 1 and record the
reason with `sta::tcl::error()` (`tcl/sta_tcl_common.hpp`); the proc calls
`sta::_check <command> [..._cmd ...]`, which raises it as a Tcl error.
Returned strings go through `sta::tcl::result()`. Positional arguments are
documented in `register_command_help` as `{<name> {type ...}}`.

Messages: with no sink, `MessageLog` keeps printed lines; a command that
reports messages calls `sta::_print_messages` (which prints
`sta_take_output_cmd`) after its SWIG call and before `sta::_check`, so warnings
appear even when it fails. `sta_read_liberty` is the first.

Test data (STA-005, plan §7): `tests/gen/gen_liberty.py` writes
`tests/data/liberty/` (`sta_tt_0p9v_nldm.lib` and its CCS, OCV and noise variants `sta_tt_0p9v_ccs.lib`, `sta_tt_0p9v_ocv.lib`, `sta_tt_0p9v_noise.lib` and `sta_tt_0p9v_mv.lib`, each with its coefficients as `.json`,
and `cells.v`, Verilog stubs of every cell). Every table is
`a + b*index_1 + c*index_2` (ns, pF), so tests compute expected values from
the `.json`, within 1e-9. Never edit the output: change the generator, run
it, and commit both; `designs_test.tcl` fails if they disagree. Add variants
as new `Variant`s, never by changing an existing library's values. The
designs of §7.2 are hand-written in `tests/data/verilog/` with SDC in
`tests/data/sdc/`; read one with
`read_verilog -netlist -library <lib> cells.v <design>.v` (cells.v must be in
the same call). `get_instances **` lists every occurrence of a module
instantiated twice (LE-4), each with its own path.

Liberty parsing (STA-010) is `liberty::parse_file`/`parse_text` with a
`liberty::Visitor` (`src/liberty/parser.hpp`): streaming, no syntax tree;
views stay valid until the call returns, so copy what you keep. Errors come
back in the `ParseResult` (ids STA-LIB-001…006) for the caller to report;
use `parse_numbers` for `values`/`index_*` lists. The Nangate45 benchmark
runs with `STA_BENCH_DATA=<layout_engine>/test_data/ISPD22__final_benchmarks`
(not in CI); record new measurements in plan §4.8.

Libraries (STA-011, plan §5.1.2): `liberty::build_file`/`build_text`
(`src/liberty/builder.hpp`) turn a file into `LibraryBuild` lists of LE data
structs without touching a session (safe to run in parallel);
`liberty::create_library(view, build)` creates the `StaLibrary` and one batch per
class. Library classes are `imported_class`: not undoable, so `view.fail()`
doesn't remove them; delete a half-made library yourself. Values are SI doubles
(library value × unit, so tests can compare exactly); equal arrays are shared.
To support a new Liberty group or attribute, handle it in the builder (else it
is counted in `unsupported_attributes`), add its field in `schema_ext.py`
(session-only: no schema version bump) and its row in `docs/OBJECTS.md`. The
engine's `libraries(root)` gives the immutable `CompiledLibraries`, recompiled
only after the listener reports a library class changed; read tables through
`CompiledTable::lookup(TableArgs)`, which follows the template's index order.

Functions and sequentials (STA-012, plan §5.1.3): `liberty::Function`
(`src/liberty/function.hpp`) parses Liberty Boolean expressions into a DAG
(`unateness`, `unateness(name, when)`, three-valued `evaluate` for case
analysis, `rename`, canonical `to_string`) and `TruthTable::of` enumerates up to
20 variables (compiled pins keep tables up to 16). The builder checks every
expression's names once the cell is complete, expands banks to one
`StaLibSequential` per bit (renaming bus, bundle and bank names to the bit),
derives pin roles and `register_class`, and infers a missing combinational
`timing_sense` with `liberty::arc_timing_sense`. The Nangate45 bench
(`LibertySequential.BenchNangate45Unateness`) checks inference against every
declared sense; run it after changing either.

CCS (STA-013, plan §5.1.4): `StaLibTable` has three parents, exactly one set:
an arc (timing tables, CCS output current, arc receiver capacitance), a pin
(its `receiver_capacitance` groups, each table keeping the group's `when`) or
the library (`normalized_driver_waveform`, named by `driver_waveform_name`).
Output current `vector`s are packed into one table on their (slew, load) grid:
`reference_times`, `vector_offsets` (n + 1 entries), `times`, `currents`; read a
vector with `CompiledTable::vector(i, j)`. `BuildOptions::skip_ccs` leaves all
CCS data out and lists `ccs` in `StaLibrary.skipped` (`sta_read_liberty -skip
ccs` in STA-017). The synthetic `sta_tt_0p9v_ccs.lib` has the NLDM library's
tables plus CCS data whose vectors are triangles of charge exactly C·V;
`LibertyCcs.BenchNangate45Ccs` measures Nangate45's CCS data.

LVF and AOCV (STA-014, plan §5.1.5): an LVF table keeps its base kind with a
`statistic` (`ocv_sigma_cell_fall` is CELL_FALL, SIGMA) and a `sigma_type`;
`CompiledArc::table(kind)` is always the nominal one, `variation(kind,
statistic, late)` the LVF one. `ocv_derate` groups are `StaLibOcvDerate` under
the library or a cell (no name index: two parents); their factor tables are
StaLibTable of kind OCV_DERATE_FACTORS. `CompiledCell::ocv_derate` and
`ocv_derate_distance` are the resolved groups (indices into
`CompiledLibrary::ocv_derates()`), `CompiledOcvDerate::factor` the clamped,
most specific lookup, and `CompiledArc::ocv_arc_depth` the resolved depth. Test
data: `sta_tt_0p9v_ocv.lib`.

Noise (STA-015, plan §5.1.6): CCS noise groups (`ccsn_first_stage`,
`ccsn_last_stage`, `input_ccb`, `output_ccb`) are `StaLibCcsnStage` under a pin
or an arc, with StaLibTable children: `DC_CURRENT` (2-D) and the vector kinds
`OUTPUT_VOLTAGE_*` and `PROPAGATED_NOISE_*`, packed like CCS output current
but into `voltages`; `make_ccs_table` packs grids of one to three axes
(propagated noise is height × width × load, times in `index_4`), so `Template`
holds four variables. Legacy noise tables (noise immunity, propagated noise
height/width, steady-state current) are arc tables; `steady_state_resistance_*`,
`tied_off` and the CCB references are arc fields, `hyperbolic_noise_*` pin
fields. `BuildOptions::skip_noise` leaves all of it out (`noise` in `skipped`).
Read it compiled through `CompiledPin`/`CompiledArc::ccsn_stages`,
`CompiledPin::ccb(name)` and `CompiledTable::vector(i, j, k)`. Test data:
`sta_tt_0p9v_noise.lib`. Nangate45 has no noise data.

Multi-voltage (STA-016, plan §5.1.7): `voltage_map` entries are
`StaLibVoltage` objects; `pg_type` is an enum and a pg_pin's `voltage` comes
from its `voltage_name`. Each pin's `power_pin`/`ground_pin` reference its
pg_pins (`related_power_pin`/`related_ground_pin`, else the cell's only
primary power/ground pg_pin), so `create_library` makes pg_pins before pins.
Names a pin or pg_pin gives (rails, bias pins, voltage names, signal levels)
are checked once the cell (or, for voltages, the library) ends. Compiled:
`CompiledCell::pg_pins`, `rail_voltage(pin, power)`, the cell flags, and
`CompiledLibrary::voltage(name)`. The variant `sta_tt_0p9v_mv.lib` adds the
cells of `mv_cells()` (level shifters, isolation, header switch, retention,
always-on, back-bias) on two supplies.

Library store (STA-017, plan §5.1.8): `liberty::build_files(executor, paths,
options)` (`src/liberty/store.hpp`) builds files in parallel, one task each,
results in file order; `load_libraries(view, builds, paths)` checks every build
(all errors together, a name twice is STA-LIB-011), deletes loaded libraries of
the same names and creates the new ones in file order. `sta_read_liberty` uses
both and reports STA-LIB-017 (and, with `-verbose`, STA-LIB-018 per unmodelled
attribute). `liberty::report_library` is
`sta_report_lib`'s text. `BuildOptions::skip_lvf` drops LVF tables.

Netlist (STA-020, plan §5.2): `netlist::FlatNetlist::link(root, libraries,
options, messages)` (`src/netlist/flat_netlist.hpp`) flattens the top design
into `HierInstance`s (index 0 is the top), `FlatInstance`s (leaves; a black box
has a null `cell`), `FlatPin`s (a leaf's Liberty signal pins, then the top
ports) and `FlatNet`s (merged by union-find over (occurrence, Net); named after
the highest segment, the rest are `aliases`). It is immutable after link: share
the `shared_ptr`. Name indexes (`find_*`, `match_*`) are built on first use;
occurrences convert both ways in O(depth) (`instance`, `pin`, `net`,
`occurrence`, `pin_occurrence`, `net_occurrence`). The engine keeps the netlist
(`engine->netlist(view)`, relinked lazily when a netlist, Placement, library or
StaAnalysis change was seen, or the default top changed; `engine->link(view)`
forces it). `sta_link -top`/`-allow_black_boxes` are StaAnalysis's `top` and
`link_allow_black_boxes` (`model::set_link`). Tests build designs with
`view.read_verilog({cells.v, design.v}, true, lib)` and
`link_unresolved_instances()` (`tests/unit/netlist_test.cpp`).

Timing graph (STA-021, plan §5.3): `graph::TimingGraph::build(netlist)`
(`src/graph/timing_graph.hpp`) makes one `Vertex` per flat pin (a
bidirectional pin's load side, then its driver side: `vertex(pin,
driver_side)`), cell edges (an arc enters `arc_to_vertex`, the driver side, and
leaves `arc_from_vertex`, the load side), net edges from every driver to every
load, and `CheckArc`s apart (`checks_at(v)`; `is_check(type)`).
Clock-tree-path and retaining arcs make nothing. Walk edges with
`for_each_out/for_each_in` (CSR, then insertions); `add_edge`/`remove_edge`
use overflow lists and tombstones, and `compact()` runs past 5 % of the edges.
`bind_corners(graph, corners)` binds each corner's cells by name and maps arcs
by (from, to, timing_type, when, timing_sense) (`CornerBinding::enabled`); an
empty corner list is the netlist's own binding. `engine->graph(view)` rebuilds
the graph when the netlist was relinked, and levelizes it.

Levelization (STA-022): `graph.levelize(disabled, messages)` walks delay edges
only (`is_delay_edge`: not removed, latch D->Q, loop-break or `disabled[edge]`),
breaks loops (iterative Tarjan, one edge per component and pass: the lowest-id
edge entering its lowest-id vertex from inside; `loop_breaks()`, `Edge::loop_break`,
STA-GRF-005), then levels by longest path (Kahn): `level(v)`, `level_count()`,
`level_vertices(l)` in id order. Pass SDC's disabled edges as `disabled` so a
user's break wins. Tests share
`tests/unit/design_fixture.hpp` (a session with the NLDM library, extra Liberty
texts and a design).

SDC framework (STA-030, plan §5.4.1): `sdc::CommandTable` (`src/sdc/`) maps
each name to an `ArgSpec` and a handler run in an `SdcContext` (the mode, a
`WriteView` joining the command's undo step, the linked netlist, messages,
`file:line`); `sdc::exec(table, context, cmdline)` runs one command with no Tcl,
as the tests do. `sdc_commands()` is the table every group registers into (add
`register_<group>(table)` there). `sdc::parse` takes flags by unique prefix and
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
tokens, `attribute` reads the filter attributes, `Filter` (`src/sdc/filter.hpp`)
parses `-filter`. Tests without Tcl substitute nested `[get_*]` themselves
(`tests/unit/sdc_objects_test.cpp`'s fixture).

SDC clocks (STA-032): constraint commands follow `src/sdc/clocks.cpp`: take
objects with `take()`/`objects()`, fill the class's target fields with
`set_targets(data, targets(...))`, `stamp()` it (mode, source, sequence), and
create it with `STA_PUT(snake, list, data, same)` (`src/sdc/constraint_util.hpp`),
which first deletes the mode's objects `same` says it supersedes, or
`STA_PUT_SPLIT` for a class with `rf`/`min_max`, which replaces only the cases the
new setting covers. Unit tests use `tests/unit/sdc_fixture.hpp` (`SdcFixture`,
`STA_ALL(f, snake, list)`). Checks that `update_sta_*` must share go in
`src/model/constraints.cpp`; a new constraint class also goes in
`incremental::is_constraint_class`.

SDC exceptions (STA-034): `StaException` with `StaExceptionPoint` children (made
after the exception, `d.exception = id`); `sdc::point_sets` reads the point options in
order (`ParsedArgs::all_of`), and `sdc::overrides`/`shape` (`src/sdc/exceptions.hpp`)
are the priority rule path tracing must use.

SDC writer and compiled constraints (STA-036): a new constraint class needs a writer in
`src/sdc/writer.cpp` (the round-trip test lists one command per class: add yours), a
line in `CompiledSdc::compile`'s list and `compile_object`, a scope in
`incremental::invalidation`, and, if SDC has one, its remove command in
`src/sdc/remove.cpp`. Get a mode's compiled constraints with
`engine->compiled_sdc(view, mode)`.

Scenarios (STA-040): `src/model/scenario.hpp`. Code that times calls
`model::ensure_scenarios(view)` first (it makes the `default` mode, corner and
scenario when none exist) and loops over `model::active_scenarios(root)`; a corner's
cells come from `engine->corner_binding(view, corner, late)`. A corner names its
libraries (`corner_libraries`), since libraries aren't saved. StaMode and
StaScenario have `has_current_access`: `current_sta_mode` scopes every generated
constraint get without `-of` (nothing when no mode is current) and short tokens
(`sta_clock:CLK`), so STA's own code and tests name the mode (`-of sta_mode:m`);
STA never sets the current mode itself.

Moving the Layout Engine pin (`rev` in `../le_project.toml`): `le install`, then
`le test sta`. A schema change in Layout Engine rebuilds everything (about 25
minutes).
