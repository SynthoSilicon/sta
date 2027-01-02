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
  undoable). Optimization leaves an `Instance` marked `dont_touch` as it
  is, with all inside it, and only resizes a `size_only` one: no edit
  refuses either.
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
  pin's does. `get_properties` returns them as `true`/`false`, and so do
  commands that return a bool: in a script test `if {$x}` or
  `$x == true`, not `$x == 1`. C++ sees `PropertyValue::Type::BOOL`.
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
  or `data(...)` for a batch); `add_coupling(node, farads)` is for neighbours
  that aren't known, and leaves `cc_other` unset. Core reads and writes SPEF too: Tcl
  `read_spef`/`write_spef`, C++ `view.read_spef(path, {.corner = "cworst"})`
  and `view.write_spef(path, corner)`.
  Global routes live in the core `GlobalRoute` class (Layout Engine's
  `docs/GLOBAL_ROUTES.md`), which global routers write and RC estimators
  read: build one with `<le/global_route.hpp>`'s `le::ext::GlobalRouteBuilder`
  (`add_wire`, `add_via`, then `create(view, ...)` or `data(...)`).
- **Liberty libraries**: users load them with Tcl `read_liberty <files>`. C++:
  `view.liberty_libraries()` (`<le/liberty.hpp>`) has their cells, pins, arcs and
  tables, in SI, ready to look up; it stays valid after the view ends. For
  anything else in a file, don't write a parser:
  `le::liberty::parse_file(path, visitor)` calls your `Visitor` for each
  group and attribute, and `le::liberty::Function::parse(text)` reads a
  `function` or `when`. Errors are returned, not thrown.
- **The schematic view**: Tcl `schematic_show_path <pins>` shows a path in one
  row, `schematic_show_clock port:clk` a clock network, and
  `schematic_write_svg` draws it; the schematic window shows the same.
  `read_liberty <files>` has cells drawn as gates, and
  `schematic_collapse` draws buses, registers and buffer chains as one. C++:
  `view.set_schematic_contents(...)`.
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

What to add where, and the traps. Before writing any of these, read its
section of the full SDK reference (in quotes): this list isn't enough to
write one from.

- **C++** ("`le_extension.cmake`", "Registration"): add
  `cmake = "le_extension.cmake"` to `[contents]`, and call
  `le_add_extension(sta CORE_SOURCES src/sta.cpp CORE_INCLUDE include
  TESTS tests/sta_test.cpp)`, all paths inside this directory. A core source
  defines `void le_ext_sta_register(le::ext::Registry &registry)` with
  the `static_assert` above. Public headers go under `include/sta/`,
  third-party libraries in `LINK`.
- **Parallelism:** oneTBB through `LINK le::tbb`, never your own threads, so
  `set_max_concurrency` caps your loops too.
- **Database classes** ("Database classes"): `schema = "schema_ext.py"` in
  `[contents]`, defining `VERSION` and `extend(schema)`. Layout Engine's
  `docs/SCHEMA.md` lists the field types and options. Every field
  `create_<type>` takes needs an `example` that differs from its default, or
  the build fails. For imported or computed data use `persistent=False` and
  `undoable=False`; `registry.add_create_check`/`add_update_check`/
  `add_delete_check` add your own validation; `view.create_<type>_batch`
  makes many objects as one edit; `shared_array=True` stores a numeric table
  many objects share. After adding, changing or removing a persistent class
  or field:
  - before the version's snapshot is committed or released: delete
    `schema_history/<VERSION>.json` and rebuild to re-record it;
  - after: bump `VERSION`, run `le makemigration`, review the migration in
    `migrations/`, rebuild, and commit `schema_ext.py`, the new
    `schema_history/` snapshot, the migration and a golden `.led` file for
    the new version together. Never delete or regenerate an earlier
    version's.
- **Geometry, and drawing it** ("Database classes": owning shapes, drawing
  them): a class owns Shapes through an `owner=True` child list, and
  `render=Render(...)` draws them in the Layout view.
- **Tcl commands** ("Tcl commands"): C++ in `TCL_SOURCES` taking and
  returning plain C types and never throwing, SWIG declarations in
  `TCL_SWIG`, and a proc in a `tcl_procs` file that calls
  `register_command_help` right after its definition (help, completion, and
  all-or-nothing rollback). What SWIG can't express goes in
  `le_ext_sta_init_tcl` with `TCL_INIT`. A script extension writes only
  the proc.
- **Object tokens and occurrences** ("Tcl commands"): take objects as tokens
  (`layer:M1`, `sta_marker:a`) and use `view.resolve_token<le::NetId>(token)`.
  A Schematic is stored once per Design, so `pin:u1/a/Y` and `pin:u2/a/Y` are
  one `PinId`: when the placement matters, use
  `view.resolve_occurrence_token(token)`, pass its `le::Occurrence` on, and
  store it in an `occurrence=True` field. `inverse="sta_probes"` on a
  reference keeps the list of objects that name a target; change that field
  only through `update_`.
- **Connectivity** ("Connectivity across hierarchy"): never flatten the
  design yourself; `view.connectivity(top)` gives a shared
  `le::FlatConnectivity`. Let the `shared_ptr` go before anything writes, and
  never keep it in `data<T>()`, a member or a capture: one still held makes
  the next read copy the whole snapshot. Keep `version()` and ask
  `changes_since(version)` instead. A net's non-default rule and shield nets
  are on each `Net` segment; for a Route, use `le::routing_rule` and
  `le::routing_shield_nets`. A wire's width is `le::wire_width`, which
  follows the rule: never keep it.
- **Routed wires** ("Shape operations"): store a route's horizontal and
  vertical paths and its vias as Wires, not Shapes: `le::shape_to_wire`, then
  `create_wire`, or `set_wire_shape` to change one.
- **GUI** ("GUI", "Modes", "Your own icons"): `GUI_SOURCES` define
  `void le_ext_sta_register_gui(le::ext::GuiRegistry &registry)`:
  `add_window`, `add_menu_item`, `add_toolbar_button`, `add_key_binding`,
  `add_font`, `add_settings_panel`, and `add_mode` for an interactive tool
  (also named in the core sources with `Registry::add_mode`); `GUI_ICONS` for
  your own icons. `read()` never waits, and gives an invalid view while an
  edit runs, so draw from `with_data<T>()`; change the design only with
  `ctx.run_tcl_command("sta_...")`.
- **Computed properties** ("Computed properties"): `registry.add_property`,
  for a value that changes too often to store. Its name starts with `sta_` on
  a class you don't own. The getter runs on every read under the reader's
  lock: only read, keep it cheap, and use the view it's given
  (`ctx.read()`, `ctx.write()`, `ctx.transaction()` and `ctx.current_*()`
  deadlock there). Never open a view inside a `with_data<T>()` callback on
  state a getter reads.
- **Overlays** ("Drawing on the design view"): `registry.add_overlay`. It runs
  on the render thread, under a shared lock, on every mouse move: read only,
  quickly, no `read()`/`write()`. Call `request_redraw()` when only your own
  state changed.
- **Settings** ("GUI": settings): `registry.add_settings`, versioned; `load`
  migrates older ones.
- **Reacting to changes** ("Being told when the database changes"):
  `registry.add_mutation_listener`, called with no lock held after a change:
  once for a whole typed line, or sooner if an extension's command or
  `ctx.read()`/`write()` follows an edit in it, so what your listener keeps
  is up to date in every view you open. Never open a view inside
  `with_data<T>()` if the listener uses that `T`: it deadlocks. With
  `event.replay` (undo, redo or a rollback) update only your own state;
  don't edit.
- **Selection, the view, files and reports** ("Selection, the design view,
  rulers and files"): members of the views, `le::ReportTable` included.
- **Resources:** data files listed in `resources` install under
  `ext/sta/` in a bundle, with any `LICENSE` and `NOTICE` files.
- **Dependencies** ("The manifest"): another extension in `[dependencies]`
  loads first and its core library is linked for you. Include its public
  headers, and reach its state with `ctx.other("dep_ext")`, preferably
  through its own API.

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
  `model.md` below). `tests/tcl/saving_test.tcl` sets up one object of every saved
  class: add a new class to it.
- **Messages** (§4.5): ids `STA-<AREA>-<nnn>`, each listed in
  `docs/MESSAGES.md`.
- **Tcl** (§4.9): STA's commands never start with `sta_get_` or
  `sta_create_`, and never reuse a generated command's words in another order.
  Every new or changed command gets an entry in `docs/COMMANDS.md`, and what a user
  does first goes in `docs/USER_GUIDE.md`, whose Tcl blocks run as a test.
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
| `si.md` | crosstalk: the victim noise solver, holding resistance |
| `spice.md` | SPICE setups, cell netlists, running simulators, reading their results, the open PDKs |
| `report.md` | text reports: tables, reference files, units, options |

Utilities (STA-003) in `src/util/`; use them rather than writing new ones:
`error.hpp` (`sta::Error`, `Result<T>`, `fail(id, text)`), `units.hpp`
(`Quantity`, `parse_unit`, `UserUnits`), `messages.hpp` (`MessageLog`, the
engine's is `engine->messages()`), `intern.hpp` (`StringPool`), `match.hpp`
(Tcl globs and anchored regexps), `tcl_list.hpp` (split/join Tcl lists
without Tcl, matching real Tcl's canonical form) and `interpolate.hpp`
(Liberty-style table lookup with linear extrapolation).

Test data (STA-005, plan §7): the synthetic libraries and `cells.v` (Verilog
stubs of every cell) are Layout Engine's (`$::env(LE_LIBERTY_TEST_DATA_DIR)` in Tcl
tests, which `le test` sets; `LIBERTY_TEST_DATA_DIR` in C++ tests, from its CMake
target `liberty`). Every table is `a + b*index_1 + c*index_2`
(ns, pF), so tests compute expected values from each library's `.json`. The
designs of §7.2 are hand-written in `tests/data/verilog/` with SDC in
`tests/data/sdc/`; read one with
`read_verilog -netlist -library <lib> cells.v <design>.v` (cells.v must be in
the same call). `get_instances **` lists every occurrence of a module
instantiated twice (LE-4), each with its own path.

Libraries (plan §3.6) are Layout Engine's: its classes (`Liberty*`), commands
(`read_liberty`, `liberty_report`), messages (`LIB-nnn`) and C++ API (`#include
<le/liberty.hpp>`, namespace `le::liberty`). The engine's `libraries(root)` is
the session's `liberty_libraries()`, compiled once per change;
`le::liberty::is_library_class` says which changes are library changes. A corner
names its libraries (`update_sta_corner -library_names`).

Power intent (STA-130) is the upf extension's (SynthoSilicon/upf), the same way: its
classes (`Upf*`), commands (`read_upf`, `upf_eval`), messages (`UPF-nnn`) and C++ API
(`#include "upf/intent.hpp"`, namespace `upf`). Its test designs are in
`[upf::test_data]`. It says what the file says; working out each cell's supply is STA's: `engine->supplies(view)`
(`src/upf/supplies.hpp`, namespace `sta::power`).

Moving the Layout Engine pin (`rev` in `../le_project.toml`): `le install`, then
`le test sta`. A schema change in Layout Engine rebuilds everything (about 25
minutes).
