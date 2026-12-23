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
  or `data(...)` for a batch). Core reads and writes SPEF too: Tcl
  `read_spef`/`write_spef`, C++ `view.read_spef(path, {.corner = "cworst"})`
  and `view.write_spef(path, corner)`.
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
pin:u2/u1/A`), and are saved in `.led` files. To find every object that references
another (a Net's probes), give the plain reference `inverse="sta_probes"`:
Root keeps `get_net_sta_probes(net)` current; change the field only
through `update_`. A command
SWIG can't express goes in `le_ext_sta_init_tcl(Tcl_Interp *)` with
`TCL_INIT`. A script extension writes only the proc layer, calling
existing Tcl commands.

**Connectivity.** One electrical net is a Net in each placement it passes
through. Don't flatten the design yourself: `view.connectivity(top)`
gives a shared, immutable `le::FlatConnectivity` (merged nets with their
leaf pins, top ports and canonical segment; leaf and hierarchical
occurrences), from Schematics plus cells' Terminals, never Placements;
dense indices with lookups to and from
occurrences, readable after the view ends. It is patched in place as each
write ends, unless someone still holds it: then the next read copies the
whole thing first (hundreds of ms and the snapshot's memory again at a
million cells). To avoid that copy:
- Fetch it when you need it and let the `shared_ptr` go before anything
  writes. Never keep it in extension state (`data<T>()`), a member, or a
  lambda's capture; fetching again is cheap.
- Inside a write, call `connectivity(top)` on that `WriteView` (it
  includes the view's own edits so far) in an inner scope that ends
  before the view, `write(label)` or transaction does.
- Don't keep one fetched through a `ReadView` while you then write, and drop it
  before a mutation listener returns.
- To follow changes between refreshes, keep `version()` (a number) and
  your own arrays by its indices, not the snapshot: indices are stable
  until a rebuild, and the next snapshot's `changes_since(version)` says
  what changed (`all` after a rebuild: start again).

`{.leaf_designs = {...}}` stops at Designs that have a netlist (a
macro). Name a net by its canonical segment wherever two tools must
agree. In Tcl: `get_pins -leaf -of net:...`, `get_nets -connected -of
net:...`, `.canonical_net`, `.segments`.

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
expensive results in your state (updated by a mutation listener). To read
that state, take a context first: `[](le::ext::ExtensionContext &ctx, const
le::ext::ReadView &view, le::InstanceId id)`, and use
`ctx.with_data<T>()`; `ctx.read()`, `ctx.write()`, `ctx.transaction()` and
`ctx.current_*()` deadlock there. For a value that differs between the
places a netlist object appears in the hierarchy (`pin:u1/a/Y` and
`pin:u2/a/Y` are one `PinId`), also take `const le::Occurrence &occurrence`
last: the Instances its token walks from the current Schematic. Never
open a view inside a `with_data<T>()` callback on that state: a reader
waiting for the state holds the lock the view waits for.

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
`ext/sta/` in a bundle, at the same relative paths. `LICENSE` and
`NOTICE` files (any suffix) at the top of the extension go along without being listed.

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

`sta` is a static timing analysis engine: SDC,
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
  everything STA computes are not. Each class's kind decides it (see
  `model.md` below).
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

Module notes are in `.claude/rules/` at the repository root. Claude Code loads
each when it opens a file of that module; other agents, and anyone planning a
change before opening its files, should read the ones it touches first. Put new
module notes there, not here, with the module's directory in the rule's
`paths`.

| Rule | Read it for |
|---|---|
| `model.md` | adding or changing a database class or option; scenarios, modes, corners (code that times calls `model::ensure_scenarios(view)` first) |
| `parallel.md` | `engine->executor()`: never your own threads, accumulate floating point per chunk and combine with `reduce` |
| `tcl.md` | SWIG functions, procs, `sta::_check`, printing messages |
| `graph.md` | `engine->netlist(view)`, `engine->graph(view)`, levelization |
| `sdc.md` | SDC commands, objects, constraint classes, exceptions, the writer |
| `parasitics.md` | `engine->parasitics(view)`, RC networks |
| `delaycalc.md` | `engine->delay_calc(view, scenario)`, slews and thresholds, effective capacitance and wire delay |
| `search.md` | `engine->mode_graph(view, mode)` (case analysis, disabled arcs), clock networks, arrivals, slack, worst paths |
| `report.md` | text reports: the formatter, golden files, units, options not available yet |

Utilities (STA-003) in `src/util/`; use them rather than writing new ones:
`error.hpp` (`sta::Error`, `Result<T>`, `fail(id, text)`), `units.hpp`
(`Quantity`, `parse_unit`, `UserUnits`), `messages.hpp` (`MessageLog`, the
engine's is `engine->messages()`), `intern.hpp` (`StringPool`), `match.hpp`
(Tcl globs and anchored regexps), `tcl_list.hpp` (split/join Tcl lists
without Tcl, matching real Tcl's canonical form) and `interpolate.hpp`
(Liberty-style table lookup with linear extrapolation).

Test data (STA-005, plan §7): the synthetic libraries and `cells.v` (Verilog
stubs of every cell) are the liberty extension's (`liberty::test_data` in Tcl,
`LIBERTY_TEST_DATA_DIR` in C++ tests, from `liberty_core`'s
`LIBERTY_TEST_DATA_DIR` property). Every table is `a + b*index_1 + c*index_2`
(ns, pF), so tests compute expected values from each library's `.json`. The
designs of §7.2 are hand-written in `tests/data/verilog/` with SDC in
`tests/data/sdc/`; read one with
`read_verilog -netlist -library <lib> cells.v <design>.v` (cells.v must be in
the same call). `get_instances **` lists every occurrence of a module
instantiated twice (LE-4), each with its own path.

Libraries (STA-018, plan §3.6) are the liberty extension's (SynthoSilicon/liberty),
which sta depends on: its classes (`Liberty*`), commands (`liberty_read`,
`liberty_report`), messages (`LIB-nnn`) and C++ API (`#include
"liberty/compiled.hpp"`, namespace `liberty`). The engine's `libraries(root)` is
liberty's per-session compiled cache (`liberty::libraries`, through
`ctx.other("liberty")`); `liberty::is_library_class` says which changes are
library changes. A corner names its libraries (`update_sta_corner
-library_names`). For development, `../le_project.toml` can point
`liberty` at a sibling checkout (`path = "../liberty"`, the extension is that
repository's root); commit it pinned by GitHub `rev`.

Moving the Layout Engine pin (`rev` in `../le_project.toml`): `le install`, then
`le test sta`. A schema change in Layout Engine rebuilds everything (about 25
minutes).
