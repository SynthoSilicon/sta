# STA engine for Layout Engine: implementation plan

| | |
|---|---|
| Status | Draft for approval (revision 2: STA objects in the database, §3.5) |
| Date | 2026-12-14 |
| Request | `plans/PROMPT.md` |
| Extension | `sta` (prefix `Sta`, Tcl commands `sta_...`), Layout Engine `>=0.3, <0.4`, extension API 1 |
| Implementer | Opus 5.5 at medium effort, one GitHub issue per pull request |

This plan turns the request in `plans/PROMPT.md` into an architecture, a design for
each component, the Layout Engine (LE) changes it needs, a test and CI strategy, and
a catalogue of GitHub issues (§10) to create once the plan is approved. Items that need
information or tools we don't have are research issues (§9), as the request asks.

---

## 0. How to work through this plan

- Take issues in the order of §10.2 (each lists its dependencies). One issue, one branch
  (`<issue-number>-<slug>`), one pull request that says `Closes #N`.
- Before coding, read `AGENTS.md` (LE's SDK rules: names, state in `data<T>()`, locks,
  `std::expected` errors, tests written with the code) and the design section the issue
  cites. Do not guess an LE API: check the header under `.le/sdk/include/`.
- Every PR: tests for what it adds, `le test sta` passing, the command reference
  (`docs/COMMANDS.md`) updated for new or changed Tcl commands, and a line in `AGENTS.md`'s
  "This extension" section for any convention the next agent must know.
- If the plan turns out to be wrong (an LE API differs, a format detail differs), make
  the smallest change that works, note it in the PR, and update this plan in the
  same PR.
- **Licensing.** OpenSTA is GPL-3.0: use it only as an external program to compare
  results against (§7.4), and never copy or paraphrase its code. OpenTimer (MIT) and the
  published papers in §12 can be studied for algorithms; code copied from an MIT/BSD
  source must keep its licence notice. Liberty, SDC, UPF and SPEF are implemented from
  their published specifications.
- **Sources for formats** (the extension is open source). Implementing a file format is
  fine; what matters is where the knowledge comes from and what lands in the repo:
  - Use only public sources: specifications published by their owners (under the terms
    they're published with), open standards (IEEE 1801, IEEE 1481), open-source tools'
    documentation and behaviour, and published papers.
  - Never use material obtained under an NDA, a tool licence or a support account (vendor
    tool manuals, SolvNet-style articles, customer or foundry documents), even if a
    contributor has access to it.
  - Never copy a specification's text, tables or example files; describe and test in our
    own words and with our own generated data (§7).
  - Commit no third-party library, SDC or other sample file unless its licence allows
    redistribution; record the licence beside it. Benchmarks read outside data from
    `STA_BENCH_DATA` instead.
  - Name vendors' tools only descriptively ("reads Liberty files"); claim no endorsement.
  - Record each source used, with its licence or terms, in §12 or in the section it
    informs. Where no public source settles a detail, make the parser tolerant, choose a
    behaviour, document it, and confirm it later against samples users may share.
- Performance decisions are backed by a benchmark (§4.8), as LE requires.
- **Database classes.** Every STA object users can see is a database class in
  `schema_ext.py` (§3.5): inputs are saved, libraries and results are session-only
  (§4.4). Read the "Database classes" part of `AGENTS.md` and LE's
  `docs/EXTENSION_SDK.md` before adding one; every create field needs an `example`.
  Use the generated `create_`/`update_`/`delete_` members and `get_` lookups: never keep
  a second copy of an object's fields in the engine except as a compiled cache (§3.3).

---

## 1. Requirements and traceability

Every item of the request maps to design sections and issues. "Research" means some
part of the item can't be completed without information or tools we don't have; each has
an issue in §9.

| # | Request item | Design | Issues | Research |
|---|---|---|---|---|
| R1 | Liberty parsing: NLDM, CCS, LVF | §5.1, §5.7 | STA-010…017, STA-050…052, STA-112, STA-113 | RES-03 (CCS waveform propagation) |
| R2 | SDC parser covering all commands | §5.4 | STA-030…036, semantics in STA-060…068, STA-110 | RES-01 (spec and format verification) |
| R3 | Concurrent scenarios (modes × PVT corners) | §5.5 | STA-040, plus scenario-indexed data everywhere | |
| R4 | UPF multi-voltage analysis | §5.11 | STA-035, STA-130…133 | RES-05 (IR-drop and voltage scaling accuracy) |
| R5 | C++ API for other extensions | §3.5, §5.14, §6 | LE-2, LE-3, LE-5, STA-100 (plus the generated database API of every class) | |
| R6 | Path delay components: incremental delay, user (SDC) derates, OCV derates (OCV, AOCV, SOCV/POCV, LVF), crosstalk deltas, and more | §5.7–§5.10, §5.13 | STA-053, STA-110…114, STA-122, STA-070 | RES-04, RES-06 |
| R7 | Multi-threaded, honouring LE's `max_concurrency` | §4.3, §6 | LE-1, STA-004, every propagation issue | |
| R8 | Net RC, including coupling capacitance, from a separate extraction extension | §5.6 | LE-9 (RC classes in the database), STA-041 (reading them), LE-14 and STA-042 (SPEF); a net without RC is timed with pin loads only (§5.6.4); placement estimates come from a separate RC estimation extension (§3.6) | |
| R9 | Readable, well-formatted text reports | §5.13 | STA-070, STA-071 | |
| R10 | Timing data never persists with the database; (follow-up decision) the user's inputs (options, corners, modes, scenarios, constraints, power intent) do | §4.4 | STA-001 (rule and test), STA-006 (class kinds checked at build time; save and reload test), STA-142 | |
| R11 | Crosstalk: glitch (bumps over a threshold) and delay deltas in timing reports | §5.10 | STA-120…124 | RES-02, RES-10, RES-11 |
| R12 | Incremental updates when objects or SDC change | §5.12 | STA-090…092, STA-036 | |
| R13 | SPICE correlation as a user-run feature (per-path decks measuring delay, setup, hold, recovery, removal, …) | §5.16 | STA-080…085, STA-124 | RES-07, RES-08, RES-09 |
| R14 | LE features where needed | §6 | LE-1 … LE-10 | |
| R15 | (Follow-up request) As many STA objects as possible in the database, so users script them with LE's generic commands (`get_properties $path .steps`, `-filter`, `report_properties`) | §3.5 | LE-4 … LE-10, STA-006, and each issue that adds a class | |

"Incremental delay" is covered both ways it is used in STA: the cell and wire delay
of each row of a path report (§5.13.2), and **added
delays** (`create_sta_delay_override -add`, §5.7.8).

"Any more you can think of": besides the listed components, the plan includes clock
latency (ideal and propagated), clock uncertainty (intra- and inter-clock), clock
reconvergence pessimism removal (CRPR), latch time borrowing, input and output external
delays, driving-cell and port-load effects, slew degradation along wires, effective
capacitance, LVF mean shift and skewness, path-based recalculation (PBA), multi-voltage
threshold shifts, voltage-scaled library interpolation, and annotated delays, transitions
and checks.

---

## 2. What Layout Engine gives us (facts this plan relies on)

Checked against Layout Engine 0.3.1's SDK (`.le/sdk`) and the source checkout, then
updated for Layout Engine `main` at f8d71c6 (December 2026), which has LE-1…LE-10.

1. **Netlist model.** `Library → Design → {Schematic, Abstract, Layout}`
   (`root.get_design_schematic/abstract/layout`). A Schematic has `Instance`s
   (`reference_design`, `reference_name`), each with `Pin`s (`net`, optional
   `direction`); `Net`s (one per bit, `bus`/`bit_index`); `Port`s (`direction`,
   `net`). A Layout has `Placement`s (`name`, `instance` link, `location`, `orientation`),
   `Route`s (`net` link) and `PhysicalPort`s. Which nets are one across
   hierarchy is Layout Engine's connectivity's to say (§3.6).
2. **Leaf cells.** `read_verilog` gives cells read from LEF a *stub* module (a Schematic
   with ports and no instances). STA therefore decides "leaf" by a Liberty cell match
   first (§5.2).
3. **Hierarchy.** Instances of non-leaf designs are hierarchical; DEF Placement names are
   hierarchical paths (`u_core/u_alu/x12`) that `link` resolves.
   `ReadView::get_instances_by_path/get_nets_by_path/get_ports_by_path` exist.
4. **LE already defines `get_pins`, `get_nets` and `get_ports` as Tcl commands**, so SDC
   (and UPF) must be evaluated in a **separate Tcl interpreter** (§5.4.1).
5. **Mutation listeners** receive `ChangeLogEntry {klass, op (CREATE/UPDATE/DELETE/NOTE),
   index, generation, parent}`, or `everything` after a file read or very large edit. An
   UPDATE doesn't say which field changed, so STA compares against its own cached copy
   (§5.12).
6. **Concurrency.** `ReadView::max_concurrency()`. LE applies it as a process-wide
   oneTBB `global_control` (clamped to ≥ 2, default 8). Extensions use the same oneTBB
   through `le::tbb` (LE-1), so its cap covers their loops.
7. **Tests.** `sta_tests` links the extension cores (`le_extensions`) but **not Tcl**.
   Everything except script evaluation (parsers, SDC argument handling) must live in the
   core so GoogleTest can exercise it. Tcl test scripts run through `le_shell`.
8. **Cross-extension C++.** `ctx.other("sta")` gives another extension a context on
   the same session, reaching STA's `data<T>()` (LE-2), and a `[dependencies]` entry
   links STA's core library and include directories into it (LE-3).
9. **Report tables** (`ReportTable`) are session-only; `write_db` doesn't save them.
10. **Schema.** STA has a `schema_ext.py` (§3.5). With any extension schema, `le` builds
    Layout Engine from source instead of using the prebuilt SDK
    (`tools/le/le/install.py`); that cost is accepted. A class with `persistent=False` is
    never written by `write_db` and needs no schema version bump or migration; a
    persistent class can't reference one (the build fails), though it may have such
    children. A saved class's schema has a history: once a version's snapshot is
    committed or released, a change means a `VERSION` bump and a migration. A `.led`
    file names STA only if it holds STA objects, and then opens only where STA is built
    in.
11. **Test data.** LE's `test_data/` (ISPD22 designs with Nangate45 CCS Liberty, SDC,
    Verilog and DEF; `aes_*` DEFs up to 5M; a hierarchical `hier/` design) is
    git-ignored. It can be used for local benchmarks only (§7).
12. **Memory.** LE issue #401: `read_verilog -netlist` peaks at 11 GB for a 1M-instance
    netlist. STA's own memory budget is in §4.8.
13. **Generic object commands.** Every readable class gets `get_<type>s` (name
    patterns, `-of`, `-filter`), `report_properties`, a Properties panel entry, and
    `get_properties`, which follows chained paths (`.wires.layer`) and returns tokens for
    references and child lists. So a path's child list `points` reads as
    `get_properties $path .steps`.
14. **Hierarchical tokens name occurrences** (LE-4). A module instantiated twice has
    one Schematic, but a token keeps the path it was reached by
    (`get_instances u_mid2/u_leaf` returns `instance:u_mid2/u_leaf`, and
    `get_instances **` lists every occurrence); `view.resolve_occurrence_token` gives the
    `le::Occurrence`, and netlist objects have a filterable `full_name`. Pin names are
    unique within their instance (`pin:u1/u2/A`).
15. **Ids carry a generation**, so a reference to a deleted object resolves to null.
    Deletes cascade to children. Batch deletes exist, and `create_<type>_batch` makes
    many objects as one edit with one `ChangeOp::BULK` change-log entry (LE-6).
16. **Field types.** Integers, `float`, `double`, `bool`, `str`, `dbu`, enums, references
    to pool classes, and lists of scalars or embedded structs. `occurrence=True` stores a
    netlist reference with its occurrence (`le::OccurrenceOf<XId>`) and `is_list=True`
    gives reference lists (LE-4); both are saved in `.led` files (LE-11, layout_engine #438).
    `time`, `capacitance`, `resistance`, `voltage`, `current`, `power` and `frequency` are
    SI doubles shown in the session's user units, also as lists (LE-10), and
    `shared_array=True` stores an immutable shared list (LE-7).
17. **Name tokens.** A `unique_per_parent` name gives `type:PARENT/NAME` under any named
    parent, and `has_current_access=True` adds `current_<type>` and lets `type:NAME`
    resolve within the current parent (LE-8).
18. **Edit validation and control** (LE-6). An extension registers create, update and
    delete checks for its classes at run time (`registry.add_create_check` and the
    like). `undoable=False` keeps a class out of undo history (still validated and
    reported to listeners); `tcl_create`/`tcl_update`/`tcl_delete=False` drop a
    generated command and `read_only=True` a field's update flag.
19. **Computed properties** (LE-5): `registry.add_property<IdT>` adds a property
    evaluated on each read, shown by `get_properties` and usable in `-filter`.
20. **Parasitics** (LE-9): the core `RcCorner` and `NetParasitics` classes
    (Layout Engine's `docs/PARASITICS.md`), session-only, built with
    `le::ext::ParasiticsBuilder`.

---

## 3. Architecture

### 3.1 Data flow

```
 Tcl: sta_* commands; SDC and UPF child interpreters; LE's generic get_sta_*s,
      get_properties, report_properties, update_sta_*, delete_sta_*s
   |  create / update / delete
   v
 LE database (STA classes, §3.5: inputs saved, results session-only) ------------------+
   core:  Design, Schematic, Instance, Pin, Net, Port, Layout, Placement,              |
          RcCorner, NetParasitics (LE-9; written by the extraction extension or LE-14's SPEF)  |
   input: LibertyLibrary..., StaCorner, StaMode + constraints, StaScenario,                |
          StaPowerIntent..., annotations, OCV tables, StaAnalysis (options)            |
   result: StaSnapshot -> StaSummary, StaPath -> StaPathStep, StaViolation,            |
          StaGlitch, StaDelayCalculation; StaCorrelationRun, StaMessage                |
   |  mutation listener (what changed)                    ^ results (batch create)    |
   v                                                       | computed properties (LE-5)|
 Engine (ctx.data<T>()): compiled snapshot of the inputs, read under one ReadView      |
   flat netlist -> timing graph -> bound libraries -> compiled constraints -> RC reductions
   -> delay calc (NLDM / Ceff / CCS, SI deltas) -> clocks -> arrivals -> required, checks
   -> CRPR, derates, AOCV, POCV/LVF, PBA -> path enumeration --------------------------+
   -> text reports, C++ API, SPICE deck writer / runner / correlation
```

### 3.2 Directory layout

```
sta/
  le_extension.toml  le_extension.cmake  AGENTS.md  CLAUDE.md
  schema_ext.py         the database classes of §3.5, made by kind (§4.4)
   schema_history/       the saved classes' schema snapshots (one per VERSION)
  include/sta/          public C++ API for other extensions (§5.14); only these are stable
  src/
    sta.cpp             le_ext_sta_register: mutation listener, computed properties, settings
    model/              helpers over the generated database API: occurrence references,
                        batch creation of results, retention, units, update checks
    results/            snapshots, paths and violations as objects; computed properties (LE-5)
    util/               units, messages, errors, interning, glob/regexp, Tcl-list codec,
                        parallel layer, table interpolation, statistics, sparse solvers
    liberty/            lexer, parser, builder (writes Sta* library objects), compiled
                        library cache, functions, CCS, LVF, noise, MV attrs (moves to
                        the liberty extension in STA-018, §3.6)
    netlist/            flat netlist, linker, names and indexes, LE id mapping
    graph/              timing graph, builder, levelizer and loop breaking
    sdc/                command table, argument parser, object queries, filters,
                        commands_*.cpp (write constraint objects), compiler, writer
    upf/                supply resolution and power states (the reader and its classes
                        are the upf extension's, §3.6)
    scenario/           corners, modes, scenarios (compiled from their objects)
    parasitics/         reading NetParasitics, moments/reduction
    delaycalc/          NLDM, Ceff, wire delay, CCS, port drive, annotations
    search/             tags, clocks, arrivals, required, checks, exceptions, latches,
                        CRPR, path enumeration, electrical limits, audit
    variation/          derates, AOCV, POCV/LVF, moments, PBA
    si/                 coupling, timing windows, victim solver, delta delay, glitch
    incremental/        change tracker, invalidation
    report/             tables, and each report
    spice/              subckt reader, dialects, sensitization, decks, runner, correlation
    engine/             engine (owns everything), update pipeline, options
    api/                implementation of include/sta/*.hpp
  tcl/
    sta.i               SWIG declarations
    sta_tcl_*.cpp       SWIG-facing C functions (plain C types)
    sta.tcl  sta_sdc.tcl   user-facing procs + register_command_help
  tests/
    unit/*.cpp          GoogleTest (all in TESTS)
    tcl/*.tcl           tcl_tests
    data/               liberty/ verilog/ sdc/ spef/ upf/ ocv/ spice/ (small, committed)
    golden/             golden report outputs
    gen/                generators for synthetic test data (Python, deterministic)
  tools/                benchmark runner, open-PDK fetch script, OpenSTA comparison script
  tools/research/       scripts behind the research findings of §9 (not run by tests)
  docs/                 USER_GUIDE.md, COMMANDS.md, OBJECTS.md (every class and property),
                        API.md, PARASITICS.md
  plans/                PROMPT.md, PLAN.md
```

`le_extension.cmake` lists sources explicitly (no globbing); each issue adds its files.
`le_extension.toml` lists every `tcl/*.tcl` in `tcl_procs` and every
`tests/tcl/*.tcl` in `tcl_tests`.

### 3.3 Engine and session state

```cpp
namespace sta {
struct SessionHolder { std::shared_ptr<Engine> engine; };   // ctx.with_data<SessionHolder>()
class Engine {                       // internally synchronized
  std::shared_mutex mutex_;          // queries shared, updates exclusive
  // Compiled from the database (§3.5); rebuilt piecewise from listener changes.
  CompiledOptions options_;  MessageLog messages_;
  CompiledLibraries libraries_;  CompiledScenarios scenarios_;  CompiledPowerIntent upf_;
  ParasiticCache parasitics_;  CompiledAnnotations overrides_;
  std::unique_ptr<FlatNetlist> netlist_;  std::unique_ptr<TimingGraph> graph_;
  // Engine-only results.
  std::vector<ScenarioState> states_;   // per scenario: delays, slews, arrivals, required...
  ChangeTracker changes_;  PathCache paths_;  SiState si_;
};
}
```

- The engine is reached only through `ctx.with_data<SessionHolder>()`, which returns
  the `shared_ptr`. All engine methods are thread-safe through `mutex_`. The mutation
  listener only appends to the change tracker (cheap; it never updates timing).
  Layout Engine calls it before an `ExtensionContext` opens a view, so every view the
  engine is asked with shows only edits it has been told of, in the middle of a typed
  line or a Transaction too.
- **Lazy update.** Any query that needs timing calls `ensure_updated()`, which runs the
  incremental pipeline if anything is dirty. `sta_run` forces it, and is the
  only command that writes result objects (§3.5.2, Snapshots).
- **The database is the source of truth for every input** (§3.5). The engine keeps a
  compiled snapshot: structs laid out for propagation, holding database ids so results
  can name their objects. Large arrays (Liberty tables, RC values) are shared with the
  database, not copied (LE-7): the snapshot holds a reference to the same immutable
  storage, and an edit in the database replaces the array rather than changing it.
- **The LE lock.** The engine opens one `ReadView` for pipeline step 1 (compiling what
  changed) and releases it. Propagation never holds an LE lock and never reads the
  database. A caller that already holds a view must use the `*_cached` API variants
  (§5.14), which never update, or pass its view to `update(view)`.

### 3.4 The update pipeline

| Step | What | Needs LE lock |
|---|---|---|
| 1 | Compile what changed: link or patch the flat netlist; recompile changed library, constraint, scenario, power-intent, annotation and option objects; collect changed `NetParasitics` | ReadView |
| 2 | Sync the graph: build or patch, levelize | no |
| 3 | Bind libraries per corner (and per voltage, §5.11) | no |
| 4 | Annotate modes: clocks, case constants, disabled arcs, I/O delays, compiled exceptions | no |
| 5 | Resolve parasitics per RC corner (NetParasitics, else pin loads only), cached reductions | no |
| 6 | Clock network pass: delays and arrivals on clock-network vertices, generated clocks | no |
| 7 | Data pass: levelized delay calc + arrival propagation, in parallel per level | no |
| 8 | Required times (reverse levels), endpoint checks, slack, CRPR refinement of violators | no |
| 9 | SI iterations, if enabled: windows → deltas → repeat steps 6–8 on what changed | no |
| 10 | Summaries (WNS, TNS, violator counts per path group and scenario) | no |
| 11 | Publish: bump `timing_version` and update `StaMessage` counts; for `sta_run` only, write the new `StaSnapshot` and its results (§5.8.10), then apply `result_retention` | WriteView (session-managed, no undo) |

Noise (glitch) analysis runs on demand (`sta_glitches`), and in `sta_run`, which stores
the failing glitches, when `glitches` or the scenario's `noise` is set.

### 3.5 Database object model

Everything a user may want to find, inspect, filter, edit or script is an object of a
class in `schema_ext.py`, so Layout Engine's generic commands work on it:
`get_sta_<type>s` (patterns, `-of`, `-filter`), `get_properties` (with chained paths
such as `.steps.pin.name`), `report_properties`, `update_sta_<type>`,
`delete_sta_<type>`, the Properties panel and selection. Two things stay outside the
database:

- **Values that change on every timing update** (a pin's arrival, slack or slew; a
  net's load). Storing them would mean millions of database writes per update. They are
  **computed properties** (LE-5): STA registers them on core and STA classes, and they
  are evaluated when read, so `get_properties pin:u1/A .sta_setup_slack` and
  `get_pins -of $cells -filter {.sta_setup_slack < 0}` work.
- **The engine's working structures** (flat netlist, timing graph, per-vertex arrays):
  compiled caches of the database (§3.3), invisible to users.

#### 3.5.1 Kinds of class

| Kind | Classes | Created by | Undo | Saved in `.led` | Users may |
|---|---|---|---|---|---|
| Simple inputs | corners, modes, scenarios, supply voltages, wire RC, annotations, SI exclusions, SPICE setups, AOCV tables and POCV coefficients set in Tcl | LE's generated `create_sta_<type>`, validated by STA's create check (LE-6) | yes, one step per command | yes | read; update; delete |
| Constraint inputs | SDC constraints (exceptions included), power intent | SDC and UPF commands in their interpreters | yes: one step per command, or per `sta_read_sdc`/`read_upf` file | yes | read; SDC's also update and delete (validated by STA's update checks, LE-6); of power intent only the whole `UpfPowerIntent` can be deleted |
| Options | `StaAnalysis` (one object) | the first `sta_set_option` | yes | yes | read; update; delete (every option back to its default) |
| Voltage models | `StaVoltageModel` | `sta_analyze_voltage_scaling`, `sta_run_spice_library_check`, `sta_set_voltage_model` (what `sta_write_voltage_models` writes) | yes | yes (they can take hours of SPICE to make); also written to a Tcl file of their own, for other designs | read; delete |
| Imported data | libraries and everything in them | `liberty_read` | no (session-managed, LE-6) | no: read again each session | read; delete a whole library |
| Results | snapshots and their summaries, timing paths and points, violations, noise results and delay-calculation details; correlation runs; messages | `sta_run`; `sta_run_spice_correlation`, `sta_read_spice_correlation`; the message log | no (session-managed) | no: recomputed each session | read; delete; keep a snapshot |

Rules:

- Inputs, options and voltage models are saved; imported data and results are
   session-only (§4.4). `schema_ext.py` makes each class through a helper named for its
   kind (`input_class`, `imported_class`, `result_class`), which sets `persistent` and
   `undoable`; the build fails on a class made any other way.
- A saved class can't reference a session-only one (§2 fact 10). Saved inputs
   therefore name libraries and library objects by name (`library_names`,
   `lib_cell_names`: patterns where SDC takes them), matched when STA compiles its
   inputs after `liberty_read`; a name that matches nothing is a warning then, not
   an error when the input is made. Saved inputs don't reference results either.
- Generated `create_sta_<type>` is the way to make simple inputs: their objects need
  nothing but their fields, and STA's create check (LE-6) validates them, so STA has no
  `sta_create_*` commands. It is turned off (LE-6) for constraint and power-intent
  classes (made only by SDC and UPF commands, which resolve objects, units and
  priorities), imported data and results. Generated `update_`
  is kept for input fields that make sense to edit (`update_sta_clock $c -period 2.0`
  is the same change as re-running `create_clock`), with STA's update check (LE-6)
  refusing what the SDC command would refuse. Result and imported fields are read-only
  (LE-6). Generated `delete_` is kept: `delete_sta_clock` deletes a clock.
- Session-managed classes (LE-6) are never children of undoable classes or of core
  classes, because a recorded delete of the parent would cascade into them and undo
  would restore them. They **reference** core objects instead. A reference to a deleted
  object reads as empty (ids carry a generation).
- Saved occurrence references and reference lists come from LE-11 (layout_engine
  #438). A reference whose object, or an Instance on its path, was deleted is saved
  unset. Constraint classes therefore also keep each point's token as text (`source`
  holds the command), and compiling them warns about a point that no longer resolves
  instead of dropping it silently (STA-030, STA-034).
- References to netlist objects are **occurrence references** (LE-4): a pin is its
  instance path from the top plus the pin, so two placements of one module are two
  objects to STA, with tokens like `pin:u_mid2/u_leaf/a`.
- Lists of objects of several kinds (an SDC `-from` mixing pins, ports, cells and
  clocks) are stored as one reference-list field per kind (`from_pins`, `from_ports`,
  `from_instances`, `from_clocks`), in the order given.
- Times, capacitances, resistances, voltages, currents and powers use LE-10's unit
  types: stored in SI, shown and filtered in the session's user units (§4.2), so
  `.slack` reads `-0.123` (ns) and `-filter {.slack < -0.05}` means ns.
- Every input object keeps `source` (`file:line`, or the command that made it) and
  `sequence` (a per-mode counter), so `sta_write_sdc` writes commands back in their
  original order and "the later command wins" rules hold.
- Tokens are LE's: `sta_clock:func/CLK` (parent-scoped names, LE-8; `sta_clock:CLK`
  inside the current mode), `liberty_cell:slow/NAND2_X1`, `sta_path:42`
  (numeric for unnamed results).
- Class names are chosen so that no generated command reads like an STA command
  (§4.9): `StaDerate`, not `StaTimingDerate` (whose `update_sta_timing_derate` would
  echo SDC's `set_timing_derate`); `StaSnapshot` for the results of an update.

#### 3.5.2 Class catalogue

Fields are summarized; the issue that adds a class defines all its fields, and
`docs/OBJECTS.md` documents them. Children are listed as `child list: Class`.

**Analysis and scenarios (inputs, STA-006, STA-040)**

| Class | Parent | Key fields and children |
|---|---|---|
| `StaAnalysis` | root (one object, `sta`, made by the first `sta_set_option`) | one field per `sta_set_option` key (§5.15), including the path-selection defaults of `sta_run` and `result_retention`; `top` (Design) |
| `StaCorner` | root | `name`; `library_names`, `early_library_names`, `late_library_names` (names of LibertyLibrary objects, which aren't saved); `process`, `voltage`, `temperature`; `rc_corner`, or `rc_corner_early` and `rc_corner_late` (names of core RcCorner objects, which aren't saved, LE-9); child list `supply_voltages`: `StaSupplyVoltage` (`supply`, `voltage`) |
| `StaMode` | root | `name`; `power_state`; `sdc_files`; user units (from `set_units`); child lists: every constraint class below |
| `StaScenario` | root | `name`; `mode`; `corner`; `setup`, `hold`, `drv`, `crosstalk`, `noise`, `active` (bools); child lists: `crosstalk_ignores`, `delay_overrides`, `transition_overrides`, `check_overrides` |

**Libraries (imported, STA-011…017)**

| Class | Parent | Key fields and children |
|---|---|---|
| `LibertyLibrary` | root | `name`, `file`, `delay_model`, the SI value of each unit, nominal PVT, the eight threshold percentages, `slew_derate_from_library`, defaults (limits, pin caps, wire load, operating conditions), k-factors (names and values), unsupported attributes (names and counts), `skipped` (`ccs`; STA-013; `noise`, STA-015); child lists `cells`, `operating_conditions` (`LibertyOperatingConditions`), `wire_loads` (`LibertyWireLoad`), `wire_load_selections` (`LibertyWireLoadSelection`), `driver_waveforms` (`LibertyTable`, STA-013), `ocv_derates` (`LibertyOcvDerate`), `default_ocv_derate_group`, `default_ocv_derate_distance_group`, `ocv_arc_depth` (default 1; STA-014); child list `voltages` (`LibertyVoltage`: `voltage_map` name and voltage; STA-016) |
| `LibertyCell` | LibertyLibrary | `name`, `area`, `dont_use`, `dont_touch`, `is_macro`, `is_pad`, `footprint`; child lists `pins`, `pin_groups` (`LibertyPinGroup`: buses and bundles), `pg_pins`, `arcs`. `register_class`, `clock_gating`; child lists `sequentials` (LibertySequential, ff, latch and statetable groups), `modes` (LibertyMode) (STA-012). `ocv_derate_group`, `ocv_derate_distance_group`, `ocv_arc_depth`, child list `ocv_derates` (its own groups) (STA-014). `is_level_shifter`, `level_shifter_type`, `input_voltage_range`, `output_voltage_range`, `is_isolation_cell`, `is_clock_isolation_cell`, `always_on`, `switch_cell_type`, `retention_cell` (STA-016). No reference to an LE Design: `sta_bind` matches cells by name (STA-020) |
| `LibertyPin` | LibertyCell | `name` (`D[3]` for a bus bit), `direction`, `bus`, `bit`, capacitances (plus rise, fall, and their ranges), limits, `fanout_load`, `function`, `three_state`, `is_clock`, `related_power_pin`, `related_ground_pin`, `min_pulse_width_high/low`, `min_period`; `state_function`, `internal_node`, `power_down_function`, register roles, `state_variable`/`state_inverted`, `clock_gate_role` (STA-012). Child list `tables` (receiver capacitance; STA-013). `hyperbolic_noise_high/low/above_high/below_low` (three coefficients each), child list `ccsn_stages` (LibertyCcsnStage; STA-015). `power_pin`, `ground_pin` (LibertyPgPin: the resolved rails), `related_bias_pins`, signal levels and their high/low values, level shifter, isolation, clock-isolation and switch pin flags, `always_on`, `isolation_enable_condition`, `switch_function`, `pg_function`, `retention_pin_class`, `retention_disable_value` (STA-016) |
| `LibertyPinGroup` | LibertyCell | `name`, `kind` (bus, bundle), `bus_type`, `bit_from`, `bit_to`, `direction`, `members` (its pins' names) |
| `LibertyPgPin` | LibertyCell | `name`, `pg_type` (enum), `voltage_name`, `voltage` (from `voltage_map`), `user_pg_type`, `direction`, `std_cell_main_rail`, `related_bias_pins`, `physical_connection`, `permit_power_down`, `switch_function`, `pg_function` (STA-016) |
| `LibertyArc` | LibertyCell | `from_pin`, `to_pin`, `related_output_pin` (LibertyPin), `timing_type`, `timing_sense` (inferred when missing, STA-012), `timing_sense_inferred`, `when`, `sdf_cond`, `mode_name`, `mode_value`, `ocv_arc_depth` (STA-014); `steady_state_resistance_*`, `tied_off`, `active_input_ccbs`, `active_output_ccbs`, `propagating_ccbs` (STA-015); child lists `tables` (timing tables, and noise immunity, legacy propagated noise and steady-state current from STA-015), `ccsn_stages` (STA-015) |
| `LibertyTable` | one of LibertyArc, LibertyPin (receiver capacitance; STA-013), LibertyLibrary (`driver_waveforms`; STA-013), LibertyOcvDerate (STA-014) or LibertyCcsnStage (STA-015) | `kind` (cell_rise … retain_fall_slew; output_current_rise/fall, receiver_capacitance1/2_rise/fall, normalized_driver_waveform (STA-013); ocv_derate_factors (STA-014); dc_current, output_voltage_rise/fall, propagated_noise_high/low, noise_immunity_*, propagated_noise_height_*/width_*, steady_state_current_high/low/tristate (STA-015)), `statistic` (nominal, sigma, mean_shift, std_dev, skewness: an LVF table keeps its base kind, so `ocv_sigma_cell_rise` is CELL_RISE, SIGMA; STA-014), `sigma_type`, `rf_type`, `derate_type`, `path_type` (STA-014), `template_name`, `variable_1`…`variable_3`, `index_1`…`index_3`, `values` (SI double arrays, shared, LE-7), `name` (driver_waveform_name), `when` (a pin's receiver_capacitance group), CCS vectors packed: `reference_times`, `vector_offsets`, `times`, `currents` (STA-013); CCSN vectors pack `voltages` the same way, on grids of up to three axes (STA-015) |
| `LibertyCcsnStage` | one of LibertyPin or LibertyArc (STA-015) | `kind` (first_stage, last_stage, input_ccb, output_ccb), `name` (a CCB's), `is_needed`, `is_inverting`, `is_pass_gate`, `stage_type`, `miller_cap_rise/fall`, `related_ccb_node`, `when`, `mode_name`, `mode_value`, `signal_level`; child list `tables` (dc_current, output_voltage_rise/fall, propagated_noise_high/low) |
| `LibertySequential` | LibertyCell | `name`, `kind` (ff, latch, ff_bank, latch_bank, statetable), `variable_1`/`_2`, `bank`, `bit`, `bits` (one object per bank bit), `clocked_on`, `clocked_on_also`, `next_state`, `enable`, `enable_also`, `data_in`, `clear`, `preset`, `clear_preset_var1/2`, `input_nodes`, `internal_nodes`, `table` (statetable rows) |
| `LibertyMode` | LibertyCell | `name`, `values`, `whens`, `sdf_conds` (one per `mode_value`) |
| `LibertyOcvDerate` | one of LibertyLibrary or LibertyCell (a cell's own group) | `name` (not an index: two parents); child list `tables` (LibertyTable kind OCV_DERATE_FACTORS, with depth and distance axes) |
| `LibertyWireLoad` | LibertyLibrary | `name`, `resistance`, `capacitance`, `area`, `slope` (library units), `fanouts`, `lengths` |
| `LibertyWireLoadSelection` | LibertyLibrary | `name`, `min_areas`, `max_areas`, `wire_loads` (one entry per `wire_load_from_area` row) |
| `LibertyOperatingConditions` | LibertyLibrary | `name`, `process`, `voltage`, `temperature`, `tree_type` |
| `StaDepthDerate` | StaCorner | (§5.9.2) `cells` (patterns, empty = every cell), `kind` (cell, net), `early_late`, `rf`, `part` (clock, data, both), `depths`, `distances`, `values`; made by the generated `create_sta_depth_derate` |
| `StaCellVariation` | StaCorner | (§5.9.3) `cells` (patterns, empty = every cell), `rf`, `early_late`, `ratio`; made by the generated `create_sta_cell_variation` |

**Constraints (inputs, children of StaMode, STA-030…036)**

| Area | Classes |
|---|---|
| Clocks | `StaClock` (`name`, `period`, `waveform`, `sources` (occurrence pins and ports), `virtual`, `add`, `propagated`, `comment`; generated: `master_clock`, `source_pin`, `divide_by`, `multiply_by`, `duty_cycle`, `invert`, `edges`, `edge_shift`, `combinational`), `StaClockLatency`, `StaClockUncertainty`, `StaClockTransition`, `StaPropagatedClock`, `StaClockGroups` (child list `groups`: `StaClockGroup` with `clocks`), `StaClockSense`, `StaIdealNetwork`, `StaIdealLatency`, `StaIdealTransition`, `StaClockGatingCheck`, `StaMinPulseWidth`, `StaMaxTimeBorrow` |
| I/O and environment | `StaIoDelay`, `StaPortLoad`, `StaDrivingCell`, `StaDrive`, `StaInputTransition`, `StaFanoutLoad`, `StaPortFanoutNumber`, `StaResistance`, `StaDrvLimit`, `StaCaseAnalysis`, `StaDisableTiming`, `StaDataCheck`, `StaDerate` |
| Exceptions | `StaException` (`kind`, `setup`, `hold`, `start`, `end`, `rise`, `fall`, `value`, `ignore_clock_latency`, `comment`; child list `points`: `StaExceptionPoint` with `role` (from, through, to), `through_index`, `rf`, and pin, port, instance, net and clock lists), `StaPathGroup` |
| Conditions, multi-voltage, limits | `StaOperatingConditions`, `StaWireLoadSetting`, `StaVoltage`, `StaVoltageArea`, `StaLevelShifterRule`, `StaDesignLimit` |

**Power intent (inputs, STA-130…132)**: the `upf` extension's classes (§3.6; its
`docs/OBJECTS.md` lists every field). `UpfPowerIntent` (root, one object) has child lists
of `UpfPowerDomain` (with its `UpfIsolation`, `UpfLevelShifter` and `UpfRetention`
strategies), `UpfSupplyPort`, `UpfSupplyNet`, `UpfSupplySet` (+ `UpfSupplyFunction`),
`UpfSupplyConnection`, `UpfPowerSwitch` (+ `UpfSwitchState`), `UpfSupplyState`,
`UpfPowerState` (+ `UpfStateTerm`: what its expressions say of each supply), `UpfPst`
(+ `UpfPstState`), `UpfVariation`, `UpfCellMapping`, `UpfPortAttribute`,
`UpfDesignAttribute`, `UpfLogicNet`, `UpfLogicPort`, and `UpfCommand` (a command that has
no effect, kept with its text so nothing is lost silently).

**Overrides and crosstalk exclusions (inputs, children of StaScenario, STA-053, STA-120)**:
`StaDelayOverride`, `StaTransitionOverride`, `StaCheckOverride`, `StaCrosstalkIgnore`.

**SPICE setup (simple inputs, STA-080)**: `StaSpiceSetup` (root; simulator, cell
netlists, command, options, step, time limit, criteria) with child lists `models`
(`StaSpiceModel`), `corners` (`StaSpiceCorner`), `supplies` (`StaSpiceSupply`) and
`pin_maps` (`StaSpicePinMap`).

**Parasitics**: the core classes `RcCorner` and `NetParasitics` (LE-9), not STA's.

**Results (session-managed, read-only)**

| Class | Parent | Key fields and children |
|---|---|---|
| `StaSnapshot` | root | `name` (`update_N`), `number`, `command` (the `sta_run` line that made it), `design`, `timing_version`, `scenarios`, the path selection used (`count`, `per_endpoint`, `setup`, `hold`, `pulse_width`, `period`, `skew`, `groups`, `slack_below`, `distinct_routes`; `-from`, `-through` and `-to` are in `command`), `keep` (exempt from retention, the one field a user can change); `glitch_scenarios`; `unchecked_clock_pins`; child lists `summaries`, `paths`, `clock_checks`, `glitches`, later `violations`. Computed: `stale` |
| `StaSummary` | StaSnapshot | `scenario`, `group`, `check` (`StaSummaryCheck`: setup, hold and each kind of clock check), `worst_slack`, `total_negative_slack`, `failing_endpoints`, `endpoints` (one per scenario, path group and check) |
| `StaPath` | StaSnapshot | what `sta_paths` prints, so that `-stored` can: `scenario`, `group`, `check` (setup or hold), `check_kind`, `start` and `end` (names; `start_pin`/`start_port`, `end_pin`/`end_port` refer to the objects), clocks (names) with their edges, times and latencies, `arrival`, `required`, `slack`, `shared_clock_credit`, `uncertainty`, `check_value`, the borrowing fields, `sigmas`, `slack_sigma`, `arrival_sigma`, `end_clock_sigma`, `check_sigma`, `shared_clock_sigma` (statistical timing), `delay_exception` (StaException); child lists `steps`, `start_clock_steps`, `end_clock_steps`, `start_master_steps`, `end_master_steps`. Later `pba` (STA-110 on). Computed: `stale` |
| `StaClockCheck` | StaSnapshot | a clock's pulse width, period or skew at a pin, with what `sta_paths` prints of it: `scenario`, `group`, `kind`, `clock`, the two ends (`start`, `end` and their edges), the amounts of the slack (with `variation`, for statistical timing), `limit` and `limit_from`, and the clock's ways as `StaPathStep` lists. Computed: `stale` |
| `StaPathStep` | StaPath (owner: one of its five lists) or StaClockCheck (one of its four) | `name`, `pin` or `port` (occurrence), `net` (occurrence) and `net_name`, `cell` (library cell's name), `rf`, `arrival`, `delay`, `through_cell`, `derate`, `crosstalk`, `ideal_latency`, `parasitics`, `slew`, `capacitance`, `fanout`, `arrival_sigma`, `delay_sigma`. Child `delay_calculation` (StaDelayCalculation, with `sta_run -delay_calculation`) |
| `StaViolation` | StaSnapshot | `scenario`, `kind` (every kind of path, clock, limit and glitch check), `name`, `pin`/`port`/`net` (occurrence), `net_name`, `slack`, `actual`, `limit`, `unit`, `path` (StaPath), `clock_check` (StaClockCheck) and `glitch` (StaGlitch) where stored |
| `StaGlitch` | StaSnapshot | one per failing receiver, type and scenario: `scenario`, `type` (`StaGlitchType`), `net` (occurrence) and `net_name`, `receiver` (name; `receiver_pin` or `receiver_port`), `slack`, `height`, `limit`, `limit_from`, `width`, `holding_resistance`; child list `neighbours`: `StaNeighbour` (`net`, `net_name`, `adds`, `alone`, `coupling`). Computed: `stale` |
| `StaDelayCalculation` | StaPathStep | `from_rf`, `input_slew`, `delay`, `slew`; of a cell `arc`, `when`, `load`, π model (`load_near`, `wire_resistance`, `load_far`), `delay_capacitance`, `slew_capacitance`, `delay_passes`, `slew_passes`, `settled`, `extrapolated`, `driver_resistance`; of a net `elmore`, `wire_response`, `crosstalk_delay`, `crosstalk_slew`; child list `neighbours` |
| `StaDelayNeighbour` | StaDelayCalculation | `net` (occurrence), `net_name`, `net_count`, `coupling`, `noise`, `start` |
| `StaCorrelationRun` | root | `name` (`decks_N`), `directory`, `setup` (the name of the StaSpiceSetup), `decks`, `missing` (decks that couldn't be made); child list `results`: `StaCorrelationResult` (`deck`, `measure`, `quantity`, `scenario_name`, `path`, `from_name`, `from_rf`, `to_name`, `to_rf`, `sta_value`, `spice_value`, `error`, `relative_error`, `slack`, `message`) |
| `StaVoltageModel` | root (saved) | made by `sta_analyze_voltage_scaling` or `sta_run_spice_library_check` (§5.11.6): `library_names` (and each library's file name and SHA-256 content hash, so a changed library is noticed), `rails`, `voltage_min`/`voltage_max`, `source` (the command and, for a SPICE check, its run directory), `method`, `max_gap`, error statistics per quantity, `early_margin`, `late_margin`, `cells`, `points` |
| `StaMessage` | root | `name` (the id), `severity`, `count`, `printed`, `first_text`, `first_source`, `muted`, `limit` (one object per message id) |

**Snapshots.** `sta_run` brings timing up to date and writes one
`StaSnapshot` holding the results it was asked for (§5.8.10). By default only the newest
snapshot is kept (`result_retention 1`), so `get_sta_paths` returns the paths of
the last update. A larger `result_retention`, or `update_sta_snapshot $s -keep true`,
keeps earlier snapshots for comparison (`get_sta_paths -of $s`), and
`delete_sta_snapshot` frees them. Commands that need current timing (reports, computed
properties) bring the engine up to date themselves but never write objects (they may run
inside a read view, where writing is impossible). After such an update the newest
snapshot reads `.stale` true until the next `sta_run`; a stale snapshot is
still a valid record of when it was made.

#### 3.5.3 Computed properties (LE-5, STA-073)

Registered by `results/properties.cpp`; `docs/OBJECTS.md` ("Timing as properties") lists
them. Evaluated in the current scenario (`current_sta_scenario`, LE-8), or the worst over
active scenarios when none is set. Reading one brings timing up to date first, using
the caller's open view. Names on core classes start with `sta_` (LE-5 requires the
prefix); names on STA's own classes don't. Analyses are named after their checks
(`setup`, `hold`), as in `sta::Analysis`.

| On | Properties |
|---|---|
| Pin and Port occurrences | `sta_{setup,hold}_{slack,arrival,required,slew_rise,slew_fall,crosstalk}`; `sta_clocks`; `sta_constant`; `sta_starts_paths`, `sta_ends_paths`; `sta_capacitance`, `sta_load`; `sta_liberty_pin` |
| Instance occurrences | `sta_liberty_cell`; `sta_{setup,hold}_slack` |
| Net occurrences | `sta_{setup,hold}_slack`; `sta_capacitance`, `sta_wire_capacitance`, `sta_pin_capacitance`, `sta_coupling_capacitance`; `sta_fanout`; `sta_rc_source` |
| STA classes | `StaScenario`: `{setup,hold}_{worst_slack,total_negative_slack,failing_endpoints}`; `StaClock`: `sinks`, `earliest_arrival`, `latest_arrival`, `skew`; `StaSnapshot`, `StaPath`, `StaViolation`, `StaGlitch`: `stale`; `StaAnalysis`: `timing_version` |

What was planned and isn't there: slack per transition (the worst is what filters need; `sta_paths`
has the rest); supplies and power domains (with STA-130); glitch slack and limit violations, which
are worked out anew by each call and so too slow for a property (`StaGlitch`, `StaViolation`); a net's
drivers, loads and neighbours, since a computed property can't be a list of objects (`.pins`,
`sta_net`); AOCV depths, which belong to paths.

The timing read last is kept beside the engine (`Kept`), by timing version, design and scenario, so that
one read costs about 0.5 µs. The mutation listener lets go of it when something timing depends on
changes, so that the update can reuse its memory. A computed number has no unit in Layout Engine, so the
getters convert to user units themselves.

#### 3.5.4 What users can write

```tcl
sta_run -check setup -count 10             ;# compute, then write a snapshot
foreach path [get_sta_paths] {
    puts "[get_properties $path .end] slack [get_properties $path .slack]"
    foreach step [get_properties $path .steps] {
        lassign [get_properties $step {.pin .rf .delay .arrival}] pin rf delay arrival
        puts [format "  %-40s %s %8.3f %8.3f" $pin $rf $delay $arrival]
    }
}
get_sta_paths -filter {.slack < 0}
get_properties [get_sta_summaries -filter {.worst_slack < 0}] {.scenario .group .worst_slack .total_negative_slack}
sta_paths -stored [get_sta_paths -filter {.check == HOLD}]
get_pins -of [get_instances **] -filter {.sta_setup_slack < -0.1}
get_properties [get_liberty_cells slow/NAND2_X1] .pins.capacitance
update_sta_clock [get_sta_clocks CLK] -period 1.2    ;# then: undo
report_properties [get_sta_scenarios func_ss]
```

Computing is `sta_run`; reading is LE's generated `get_sta_<type>s` and
`get_properties`; printing is `sta_report_*` (naming rule in §4.9).

### 3.6 Shared extensions and connectivity (STA-018, STA-023, STA-130)

Libraries, power intent and connectivity are not only STA's: power analysis, placement,
synthesis and ECO tools, extraction and IR drop read them too. So each moves to where
every tool can reach it, and STA becomes one of its users:

- **Connectivity → Layout Engine core (LE-13, layout_engine #481).** LE gives a cached,
  immutable snapshot of a top Design's connectivity across hierarchy: leaf occurrences,
  merged nets (a canonical name and occurrence, the other segments as aliases, the leaf
  pins and top ports on each) and the Placement of each leaf, with dense indices. The
  caller says which Designs are leaves. §5.2's `link()` is built on it, and so is the check
  that an overridden net delay's pins are on one net (`le::same_net`).
- **Liberty → the `liberty` extension** (its own repository,
  `SynthoSilicon/liberty`; prefix `liberty`; done in STA-018). It takes §5.1 whole:
  - the parser, builder and compiled model;
  - the library classes, renamed by the prefix rule (`StaLibCell` → `LibertyCell`,
    `sta_lib_cell:LIB/CELL` → `liberty_cell:LIB/CELL`);
  - `sta_read_liberty` and `sta_report_lib`, now `liberty_read` and `liberty_report`;
  - its messages, the test-data generator and libraries of §7.1, and the Nangate45
    benchmarks;
  - the Liberty notes of §0 and §12.

  Its compiled model (`liberty::CompiledLibraries`) is its public C++ API.
  `liberty::libraries(ctx, root)` (`liberty/session.hpp`) is the session's compiled
  libraries, kept by liberty's own mutation listener and recompiled only after a library
  changed; STA's engine calls it with `ctx.other("liberty")`, so every extension shares
  one copy. liberty has its own copies of the small utilities it uses (errors, units,
  globs, Tcl lists, interpolation; ids `LIB-nnn`) and runs on oneTBB. Its test libraries
  stay in its source tree: dependents' Tcl tests find them with `liberty::test_data`,
  their C++ tests with `liberty_core`'s `LIBERTY_TEST_DATA_DIR` CMake property (a bundle
  doesn't need them). `sta_read_liberty -corner`/`-min`/`-max` are gone: `liberty_read`
  returns the libraries, and `update_sta_corner -library_names` lists them. STA keeps
  what is about timing: binding cells to the netlist (§5.2), corners naming libraries
  (§5.5), and everything that reads the compiled model.
- **UPF → the `upf` extension** (its own repository, `SynthoSilicon/upf`; prefix
  `upf`; STA-130). It holds the power-intent classes of §3.5.2 and
  §5.11.1's interpreter and reader. STA keeps supply resolution, power states in
  scenarios and multi-voltage timing (§5.11.2–§5.11.6), which need Liberty's pg_pins and
  the flat netlist. SDC's own multi-voltage commands (`set_level_shifter_strategy` and
  so on, STA-035) stay in STA's SDC.
- **RC estimation → its own extension** (its own repository, specified separately).
  Estimating RC from placement (wire R and C per length from the LEF layers, pin
  locations, a tree per net) writes core `NetParasitics` objects, as an extractor does,
  so it is a producer of RC and not part of timing. STA never depends on it: it reads
  whatever `NetParasitics` exist (§5.6), whoever wrote them, and estimates nothing
  itself: no placement estimates and no wire-load models (§5.6.4).

STA lists the liberty and upf extensions in `[dependencies]` (`le_extension.toml`). The project adds
them by GitHub pin in CI (`le add --github … --rev`) and by `path` to a sibling
checkout for development. A saved STA class names their objects (a corner's
libraries, a mode's power state) rather than referencing them, as it does today.

**Order.** None of this changes the open stack (STA-020…STA-040). STA-018 comes right
after it merges, before STA-041 and STA-050 add more uses of the library classes: one
pull request with one rebuild renames them everywhere. STA-023 follows LE-13, and
STA-130 starts the `upf` extension when M13 begins.

---

## 4. Cross-cutting conventions

### 4.1 Code

- C++23, namespace `sta` (sub-namespaces per module, e.g. `sta::liberty`). Headers
  under `src/` are private. Only `include/sta/` is API.
- Errors: `std::expected<T, sta::Error>` (`struct Error { MessageId id; std::string text; }`).
  No exceptions across module boundaries; parsers may throw internally but catch at
  their entry point.
- No globals or statics holding state (LE rule): `le_shell` and `le_tcl` each link a copy.
- Ids are dense `uint32_t` wrappers (`VertexId`, `EdgeId`, `FlatPinId`, `TagId`, …)
  with an invalid value. Arrays of structs only where measured to win.
- Every target compiles with `-Werror=return-type` (LE). Also turn on `-Wall -Wextra`
  for STA sources and keep them warning-free.

### 4.2 Units and precision

- **Internal units are SI**: seconds, farads, ohms, volts, amperes, watts, metres.
  Storage is `float` (tables, per-vertex results); computation is `double`.
- Liberty values are converted at load (`time_unit`, `capacitive_load_unit`,
  `pulling_resistance_unit`, `voltage_unit`, `current_unit`, `leakage_power_unit`).
- **Slews are stored canonically** as the duration of an equivalent 0–100 % linear ramp
  (§5.7.2). Each library's threshold convention is applied only at its table lookups and
  in reports.
- **Tcl units.** STA commands, and LE's generic commands on STA objects, take and return
  times, capacitances, resistances and so on in the *user units*: the current mode's
  `set_units`, else the first loaded library's units, else ns/pF/kΩ/V/mA/mW. Database
  fields are SI; LE-10's unit types convert them for display and filters, with STA
  setting the session's user units. Lengths are in microns, as everywhere in LE.
  `sta_units` shows them.
- **Database fields** holding Liberty table data and RC values are `float` arrays
  (LE-7); scalar physical values are `double` unit-typed fields (LE-10).

### 4.3 Parallelism (honours `max_concurrency`)

- `src/util/parallel.hpp` is the only place that touches a threading library:
  `parallel_for(n, grain, fn(begin, end))`, `parallel_invoke(fns...)`, a `TaskGroup`,
  per-thread scratch (`ThreadLocal<T>`), and deterministic reductions.
- **Backend.** oneTBB through `le::tbb` (LE-1). LE's process-wide `global_control`
  already caps every TBB task at `max_concurrency`, so STA never creates its own
  `global_control`. Until LE-1 ships, and when `-DSTA_PARALLEL=threads` is set, a small
  `std::jthread` pool sized from `ReadView::max_concurrency()` (re-read at each update)
  implements the same interface. `-DSTA_PARALLEL=serial` exists for debugging.
- **Where it's parallel.** Liberty loading (one task per file), SPEF parsing (LE-14,
  chunked by `*D_NET`), graph build (per instance, with prefix sums), per-level delay calc and
  arrival, reverse-level required times, endpoint checks, path enumeration per endpoint,
  SI per victim net, glitch per net, SPICE simulation jobs (processes, at most
  `max_concurrency` at once).
- **Rules.** No locks in hot loops. A task writes only its own vertex's or edge's slots.
  Scratch is per thread. Floating-point reductions (TNS, sums) run in a fixed order
  (per-chunk partials combined in index order), so **results are identical for any thread
  count** (tested in STA-141).

### 4.4 What is saved: inputs, never timing data

- **Saved** in `.led` files by `write_db`: what the user set up, so a design reopens with
  its constraints. Options (`StaAnalysis`), corners, modes, scenarios, every SDC
  constraint (exceptions included), power intent, annotations, SI exclusions, SPICE
  setups, AOCV tables and POCV coefficients made in Tcl, and voltage models (§3.5.1).
- **Never saved:** Liberty libraries (read again with `liberty_read`), every result
  (snapshots, paths, points, violations, noise results, correlation runs; recomputed by
  the next `sta_run`), messages, and the engine's caches in `data<T>()`.
- **Enforced at build time.** `schema_ext.py` makes every class through `input_class`,
  `imported_class` or `result_class`, which set `persistent` and `undoable` for its
  kind; `extend()` refuses a class made otherwise or with its kind's flags changed.
  LE's own rule that a saved class can't reference a session-only one does the rest
  (saved inputs name libraries by name, §3.5.1).
- **A design without STA objects doesn't need STA.** A `.led` file names STA only if it
  holds STA objects (§2 fact 10). STA therefore makes no object until the user does:
  `StaAnalysis` comes from the first `sta_set_option`, and until then the engine uses
  the options' defaults.
- **Schema versions.** Saved classes have a history (`schema_history/<VERSION>.json`)
  and a golden `.led` file per version (`tests/data/led/<VERSION>/`), loaded by a test so
  old files keep opening. Until STA's first release (its first `v*` tag), the 0.1.0
  snapshot and golden file are re-recorded when a pull request changes a saved class,
  instead of bumping `VERSION`: no saved file from before a release needs to open.
  From the first release on, a change to a saved class bumps `VERSION`, adds a migration
  (`le makemigration sta`) and a golden file, as `AGENTS.md` says.
- `NetParasitics` and `RcCorner` (LE-9) are extraction data owned by LE; whether they
  persist is LE's and the extraction extension's decision. They don't: read the SPEF again. Report tables (STA-072) are session-only by LE's design.
- User preferences (report precision and the like) may go in LE's `settings.json` via
  `Registry::add_settings`. That is not the database.
- Tests: STA-006 saves and reopens `StaAnalysis` and loads every golden file.
  `tests/tcl/saving_test.tcl` (STA-142) does a full timing run with an object of every
  saved class: after `write_db`, `db_info` (what `le check` reads) names no other class, a
  new session's `read_db` has every input and no library or result object, and with
  `liberty_read` and `read_spef` again `sta_run` gives the same reports as before. A new
  saved class fails it until the test sets one up.

### 4.5 Messages

- Every diagnostic has an id `STA-<AREA>-<nnn>` (areas: `LIB`, `LNK`, `GRF`, `SDC`, `UPF`,
  `PAR`, `DLY`, `SRC`, `VAR`, `SI`, `INC`, `RPT`, `SPC`, `API`) and a severity (info,
  warning, error), and is listed in `docs/MESSAGES.md` with an explanation.
- `MessageLog` prints the first N of each id (default 100), then counts the rest. It
  supports `sta_mute`, `sta_unmute`, `sta_set_message_limit`,
  and `sta_message_counts` (counts per id). Parsers report `file:line: [STA-SDC-012] …`.
- Each message id that has occurred is a `StaMessage` object (§3.5.2) with its count,
  first text and first source, updated after each command (pipeline step 11), so
  `get_sta_messages -filter {.severity == ERROR}` works. Whether it is muted and its limit are
  fields of the same object. `results::store_messages` compares the log with the objects where a
  command's messages are printed, and writes only when they differ.

### 4.6 Determinism

The same inputs give byte-identical reports for any thread count and any run. Tie-breaks
(equal slacks, equal arrivals) go by stable ids, then by names.

### 4.7 Testing

- **Generated tests.** LE generates create/delete/undo/redo and per-field update tests
  for every class in `schema_ext.py` from its fields' examples (`sta_generated_tests`);
  keep examples meaningful.
- **Unit tests** (GoogleTest, `tests/unit/`) beside each module. Use synthetic
  libraries whose delays follow closed-form formulas (STA-005), so expected values can be
  computed by hand in the test.
- **Tcl tests** (`tests/tcl/`) for each user command: options, errors, help registered.
- **Golden reports** (`tests/golden/`) for report formatting on small designs.
  `STA_UPDATE_GOLDEN=1 le test sta` rewrites them; a diff is reviewed in the PR.
- **Equivalence tests**: incremental == full re-time (STA-092), N threads == 2 threads
  (STA-141), `write_sdc` → `read_sdc` round trip (STA-036).
- **Reference comparison** (optional, local): `tools/compare_opensta.py` runs OpenSTA,
  if installed, as an external program on the same inputs and compares endpoint slacks
  within a tolerance (§7.4).
- **Large and slow tests** (ISPD22, aes 1M, SPICE) are skipped unless `STA_BENCH_DATA` /
  `STA_SPICE` are set, so `le test sta` stays fast.

### 4.8 Performance targets

`tools/bench.py` (§7.3) measures all but the first; its results are in
`benchmark_results/`. Targets are revised with measurements, never by intuition.
Machine: 8 cores, `max_concurrency 8`. One thread is one processor: Layout Engine's
`max_concurrency` is at least 2.

| Metric | Target |
|---|---|
| Liberty lexing and parsing | ≥ 150 MB/s per thread (Nangate45 CCS, 46 MB, < 0.4 s) |
| Full timing, 1M instances, 1 scenario, SPEF RC, NLDM+Ceff, no SI | < 60 s; ≥ 4× faster than 1 thread |
| Extra scenario (same graph) | < 0.8 × the first scenario's time |
| STA memory, 1M instances, 1 scenario, RC reduced (excluding LE and raw parasitics) | < 4.5 GB, with 13 timing edges an instance |
| Incremental: one instance resized on a 1M-instance design | < 100 ms to an updated WNS |
| `sta_paths -count 1000` after an update | < 2 s |
| `liberty_read` of Nangate45 CCS (46 MB) into objects | < 2 s; library objects ≤ 2× the file size in memory |
| `sta_run` writing 1000 paths (about 50 points each) and the violations after an up-to-date update | < 1 s |
| Computed property, e.g. `.sta_setup_slack` on 1M pins with `-filter` | < 2 s |

Measured so far (Release build, x86_64 under WSL2):

| Date | Issue | Metric | Result |
|---|---|---|---|
| 2026-12-14 | STA-010 | Liberty lexing and parsing, Nangate45 typical CCS (47.3 MB), null visitor, 1 thread | ~400 MB/s (0.12 s), 0 errors; `LibertyParser.BenchNangate45Ccs` with `STA_BENCH_DATA` |
| 2026-12-18 | STA-012 | Building Nangate45 typical CCS into build lists (no session), with every expression checked and every missing sense inferred, 1 thread | 0.14 s; all 828 declared combinational senses equal the inferred ones; 29 sequential cells; `LibertySequential.BenchNangate45Unateness` |
| 2026-12-18 | STA-013 | Building Nangate45 typical CCS with its CCS data (110,936 output current vectors, 3,824 receiver capacitance tables), then with `skip_ccs`, 1 thread | 0.26 s and 20.7 MB of table arrays (distinct, shared counted once); `skip_ccs`: 0.16 s and 1.6 MB, 13× less; no grid point without a vector; `LibertyCcs.BenchNangate45Ccs` |
| 2026-12-18 | STA-017 | `liberty_read` of Nangate45 typical CCS (47.3 MB) into objects: building, then creating the library's objects in one batch per class | 0.25 s (0.24 s build, 0.007 s create), target < 2 s; typical and slow CCS built in parallel: 0.49 s on 1 thread, 0.24 s on 2; the memory target isn't measured yet (STA-140); `LibertyStore.BenchNangate45Read` |
| 2026-12-25 | STA-092 | From an edit to the worst slack, 1M cells (rows of flop, five gates, flop; no RC but on one net; the clock's nets are the only large ones) | resize 24 ms, target < 100 ms; one net's RC 10 ms; reconnected pin 0.32 s; inserted buffer 0.81 s; in full 4.1 to 4.5 s. A reconnected pin or a buffer still has passes over the whole design, for STA-140. With a net that has a load in every gate (714,000), next to nearly every edit, its loads are added up again: resize 211 ms, one net's RC 116 ms. `Incremental.BenchEditToSlack` and `BenchEditToSlackHugeNet` with `STA_BENCH=1 STA_BENCH_ROWS=142857` |
| 2026-12-26 | STA-100 | `estimate_resize` of one gate, 1M cells (the same rows) | 0.016 ms, against 29 ms to make the change and update. In `Incremental.BenchEditToSlack` |
| 2026-12-26 | STA-073 | `get_pins -filter {.sta_setup_slack < 0.3}` over every pin of the same 1M cells, timing up to date | 1.5 s, target < 2 s for 1M pins; by a field, 0.16 s. In `Incremental.BenchEditToSlack` |
| 2026-12-25 | STA-092 | The same on ISPD22's AES_1 (16,509 cells) and CAST (12,682), their own SDC, no RC, by Tcl commands | resize 2.4 to 3 ms, reconnected pin 11 to 18 ms, inserted buffer 15 to 19 ms; linked and timed in full 64 to 87 ms; `incremental_bench_test.tcl` with `STA_BENCH_DATA` |
| 2026-12-25 | STA-140 | The first design again, with the clock network kept over edits no clock gets to, and room for more in the delays' arrays | inserted buffer 0.31 s (0.81 s before), reconnected pin 0.21 s (0.32 s), resize 26 ms. What is left of a buffer is mostly in the graph, the slack, the derates, the corner's cells and the mode's arcs, 30 to 70 ms each |
| 2026-12-25 | STA-122 | Timing in full with crosstalk, 21,000 cells whose 18,000 nets have three to five RC nodes and one or two neighbours | without 0.24 s; one pass 1.55 s (1.79 s before the noise solver and the alignment search were sped up), two passes 2.95 s (3.2 to 4.0 s); 8 threads: 0.06, 0.26 and 0.46 s. The solver's steps (72 a pulse) and the exponentials of the victim's response are what is left. `Incremental.BenchCrosstalk` with `STA_BENCH=1` and `STA_BENCH_THREADS` |
| 2026-12-27 | STA-122 | The same with drivers that saturate | without 0.25 s; one pass 2.35 s (6.1 s as first written), two passes 4.5 s, one thread. Followed in steps for each of up to 13 alignments; the time is spread over the steps, the crossings and the pulses |
| 2026-12-27 | STA-123 | Glitches of the same design, 72,000 in four regions | 1.9 s, 1.0 s before a holding transistor's resistance followed the glitch's height: noise between the rails takes about three solutions instead of one |
| 2026-12-27 | STA-140 | The whole list, on ISPD22's AES_1 61 times over (1,007,049 Nangate45 cells, 4.1M pins, 13.1M timing edges, RC on 1.03M of 1.19M nets), 8 threads; `benchmark_results/2026-12-27_1007049.json` | full timing 6.2 s, 11.1 s before this issue, and 25.1 s on one processor: 4.0×; another scenario 3.1 s, half of the first; resize 90 ms, one net's RC 71 ms, inserted buffer 0.88 s, reconnected pin 0.64 s; 1000 paths reported in 0.63 s; `sta_run` with 1000 paths 0.79 s; slack filter over all pins 6.6 s, 1.6 s for each million; library read in 0.26 s and 44 MB; STA memory 4.1 GB, of which timing in full 3.4, 5.2 before; with CCS 25.5 s. Other work ran on the machine; a run half an hour earlier took 5.6 s (4.5×), another scenario 3.4 s, a resize 76 ms |
| 2026-12-27 | STA-034 | A file with a line for each of 16,000 pins, on the same 1M cells | `set_false_path` 6.6 s, 57 s before; `set_multicycle_path` 5.1 s, 35 s before; 4,000 lines 0.5 s and 0.35 s. Each still looks at every earlier one. In `tools/bench.py` |

Two targets are others than at first:

- **Memory** was to be below 3 GB. Nangate45 has an arc for each condition of a cell's
  other inputs: 10.2M of them, 10 to an instance, and 2.9M net edges. Delay calculation
  takes 1.9 GB of the 4.1, of which 1.0 is each edge's 80 bytes of delays and transitions
  (`PackedTiming`); the linked netlist takes 0.7, the graph 0.55, the wires' reduced RC 0.3.
- **`sta_run` with 1000 paths** was to take 0.5 s. It takes 0.8 s. In a
  profile more than half of the time finds the paths, a fifth the violations (195,637
  endpoints fail hold here) and a tenth writes objects: no one part is left that would
  halve it.

Delays aren't shared between scenarios: another one takes 0.50 to 0.62 of the first's
time, within its target, and sharing needs the same corner, transitions and case values.

### 4.9 Tcl conventions

- Three layers, as `AGENTS.md` says: SWIG C functions with plain C types and status
  codes (`sta_..._cmd`), procs in `tcl/*.tcl` that parse flags and raise Tcl errors, and
  `register_command_help` right after each proc.
- **Object tokens.** STA returns and accepts LE's tokens: occurrence tokens for the
  netlist (`instance:u1/u2`, `pin:u1/u2/A`, `port:clk`, `net:u1/n3`; LE-4) and the
  generated tokens of STA's classes (`sta_clock:func/CLK`, `liberty_cell:slow/INV_X1`,
  `liberty_pin:slow/INV_X1/A`, `sta_scenario:func_ss`, `sta_path:42`; §3.5).
  Plain names and patterns are accepted where SDC accepts them.
- **STA command names never echo a generated one.** LE generates `get_sta_<type>s`,
  `create_sta_<type>`, `update_sta_<type>`, `delete_sta_<type>` and
  `current_sta_<type>` (LE-8) for STA's classes. STA's own commands:
  - never start with `sta_get_` or `sta_create_`: reading is always LE's generated
    commands and `get_properties`, and simple inputs are made with `create_sta_<type>`;
  - never use the same words as a generated command in another order (a plural `s`
    ignored): no `sta_update_snapshot` beside `update_sta_snapshot`;
  - use their own words, one or two plain ones for what the user gets: `sta_paths`,
    `sta_clock_pulses` and `sta_explain_delay` print, `sta_run` computes and writes the
    results as objects, `sta_bind`, `sta_use_scenarios`, `sta_set_option` and `sta_mute`
    set something, and `sta_read_*`/`sta_write_*` name the format of the file they
    read or write.

  A test (STA-006, run over all commands in STA-142) compares every registered `sta_*`
  command with the generated names and fails on either kind of near match.
- **STA's own files are Tcl.** A file STA writes for itself (voltage models, SPICE
  manifests and results, `sta_write_sdc`) is a script of STA commands, read back with
  `source` or the command that sources it, so users can read, edit, generate and reuse
  it like any other script. Never JSON or a private format. Industry formats (Liberty,
  SDF, SPEF, SPICE decks) and LE's CSV export of report tables are kept as they are.
- Commands that make objects return their tokens (`liberty_read` its libraries,
  `sta_run` its snapshot). A new way to read a value is a property or a class,
  never a new command.
- What an SDC query returns is a Tcl list of tokens, which Tcl's own list commands and
  LE's `get_properties` take. Very large ones cost about a second for each million objects (§9.3).
  Work that needs fast answers uses the C++ API (§5.14).
- Outside SDC, names, options and report layouts are STA's own, never another timing
  tool's.

---

## 5. Component designs

### 5.1 Liberty (STA-010…017)

All of §5.1 moves to the `liberty` extension in STA-018 (§3.6). Its classes and commands
are renamed there; the design stays as written.

#### 5.1.1 Lexer and parser (STA-010)

- Reads a whole file (`mmap`), or `.gz` through zlib when CMake finds `ZLIB`
  (`find_package(ZLIB)` in `le_extension.cmake`, `LINK ZLIB::ZLIB`,
  `STA_HAVE_ZLIB`).
- Tokens: identifiers (Liberty names may contain `.`, `[`, `]`, `!`, `'`, `*`, `+`, …;
  lex them generously and let the grammar decide), numbers, quoted strings (with
  backslash-newline continuation inside them), `( ) { } , ; :`. Comments `/* */` and
  `//`, and backslash-newline continuation outside strings.
- Grammar: `group := id '(' args? ')' '{' stmt* '}'`, `simple := id ':' value ';'?`,
  `complex := id '(' args ')' ';'?`. Handle the specials:
  `include_file(path)` (relative to the including file), `define(attr, group, type)`,
  and `define_group(name, parent)`.
- **Streaming interface** (no full AST, to save memory on multi-GB libraries):
  `Visitor::begin_group(name, args, loc)`, `simple(name, value, loc)`,
  `complex(name, values, loc)`, `end_group(loc)`. Values are string views into the buffer.
  Number lists (`"0.1, 0.2"`) are parsed with `std::from_chars` into a reusable float
  buffer.
- Errors carry `file:line`. Recover by skipping to the next `;` or `}`. Stop after 100
  errors.
- Benchmark: lexing and parsing the Nangate45 CCS library (from `STA_BENCH_DATA`) with
  a null visitor.

#### 5.1.2 Library model (STA-011)

The builder (a parser visitor) writes the library as the objects of §3.5
(`StaLibrary` → `StaLibCell` → `StaLibPin`, `StaLibPgPin`, `StaLibArc` → `StaLibTable`,
…) in one session-managed batch (LE-6). Identical index and value arrays are interned
while building, so equal tables share one array (LE-7). The engine then compiles a
`CompiledLibraries` cache from those objects (arc models with interpolation-ready
tables, pin capacitances, function DAGs) that references the same arrays. The model
below describes the content; its spelling as database fields is decided in STA-011 and
written into `docs/OBJECTS.md`.

```
Library   name, path, units, nom_process/voltage/temperature, operating_conditions{},
          thresholds{input/output_threshold_pct_rise/fall, slew_lower/upper_threshold_pct_rise/fall,
          slew_derate_from_library}, defaults{max_transition, max_capacitance, max_fanout,
          fanout_load, input/output/inout_pin_cap, wire_load, wire_load_mode, operating_conditions},
          templates{lu_table_template, output_current_template, ocv_table_template, ...},
          wire_load{name → (resistance, capacitance, slope, fanout_length table)},
          wire_load_selection{}, bus_types{}, voltage_map{}, cells[], cell_index, k-factors
LibCell   name, area, dont_use, dont_touch, is_macro/is_pad, footprint, flags (sequential kind,
          level shifter, isolation, always_on, switch, retention, clock-gating ICG type),
          pins[] (buses expanded to bits, plus bus records), pg_pins[], arc_sets[],
          sequentials[], statetable, mode_definitions[], ocv_derate_group
LibPin    name, direction, capacitance (+rise/fall, +_range min/max), max/min_capacitance,
          max_transition, max/min_fanout, fanout_load, function, three_state, clock flag,
          clock_gate_{clock,enable,test,obs}_pin, related_power/ground_pin,
          input/output_signal_level, pulling_resistance, min_pulse_width_high/low,
          min_period, driver_type, internal_node, CCS receiver caps, noise data (§5.1.6)
ArcSet    from_pin, to_pin, timing_type, timing_sense, when (expr + text), sdf_cond, mode,
          arcs[≤4] (in_rf → out_rf), each pointing at a TimingModel
TimingModel  NLDM delay+slew tables or constraint table; optional CCS, LVF, CCSN parts
Table     axes (variable enum + values, shared), values (float), 0–3 dimensions;
          arrays interned (hash of contents) and shared between equal tables
```

- Support every `timing_type`: `combinational`, `combinational_rise/fall`,
  `three_state_enable/disable(_rise/_fall)`, `rising_edge`, `falling_edge`, `preset`,
  `clear`, `setup_/hold_/recovery_/removal_/skew_rising/falling`,
  `non_seq_setup_/non_seq_hold_rising/falling`,
  `nochange_high_high/high_low/low_high/low_low`, `min_pulse_width`, `minimum_period`,
  `max_clock_tree_path`, `min_clock_tree_path`, `retaining_rise/fall` (stored, not used).
- Table variables: `input_net_transition`, `total_output_net_capacitance`,
  `related_pin_transition`, `constrained_pin_transition`,
  `related_out_total_output_net_capacitance` (the third axis of multi-output cells'
  delay and LVF tables), `output_net_length`,
  `output_net_wire_cap`, `output_net_pin_cap`, `input_transition_time` (CCS),
  `time`, `input_noise_width`, `input_noise_height`, `input_voltage`,
  `output_voltage`, `iv_output_voltage`, `normalized_voltage`, `path_depth`,
  `path_distance`. Index order
  comes from the template, never assumed. Templates with other variables (power,
  routing and DFM ones such as `routing_width` or `defect_size_diameter`) are kept as
  unsupported and counted.
- Power groups (`internal_power`, `leakage_power`) are parsed and dropped. Every other
  attribute STA doesn't model is counted per name (`sta_report_lib -unsupported`), never
  silently lost.
- `operating_conditions` and k-factors are stored. k-factor scaling is applied only when
  `liberty_k_factor_scaling` is on (off by default; warn once if a corner's PVT differs
  from the library's nominal and no matching library exists).
- How STA-011 builds it:
  - The builder (`liberty/builder.hpp`) is a visitor that fills plain build lists of LE
    data structs, touching no session, so STA-017 can build files in parallel. It then
    creates the `StaLibrary` and one batch per class beneath it (`create_<type>_batch`),
    in file order. Library classes aren't undoable, so a failed view leaves them: the
    builder deletes a half-made library itself.
  - Templates aren't objects: each table stores its variables and indexes (a table's
    own `index_*` replacing its template's). Values and indexes are SI doubles, so
    they round-trip exactly (library value × unit); equal arrays are interned.
  - A bus makes one `StaLibPin` per bit (`D[3]`) and a `StaLibPinGroup`; a pin group
    inside it overrides its bits. A bundle's members are pins of their own names.
    Timing on a bus applies to every bit, related to every bit of a related bus.
  - A pin without `capacitance` takes the library's default for its direction; rise
    and fall take `capacitance` unless given.
  - Any error in a file (`STA-LIB-007`…`013`) makes nothing.
  - `CompiledLibraries` (`liberty/compiled.hpp`) is immutable and shares the tables'
    arrays. The engine recompiles it when the listener reports a library class
    changed, reusing each library that still exists unchanged (same id and
    generation); an in-place update of a library object recompiles all.
  - STA-011 adds a minimal `sta_read_liberty files…` (serial; a library already
    loaded is refused) so libraries can be read from Tcl; STA-017 adds the rest of
    §5.1.8.

#### 5.1.3 Functions and sequentials (STA-012)

- Boolean grammar: `!A`, `A'`, `A&B`, `A*B`, `A B` (juxtaposition is AND), `A|B`, `A+B`,
  `A^B`, parentheses, `0`, `1`, and pin or internal names (`IQ`, `IQN`). The parser
  returns an expression DAG. A cell with ≤ 16 variables also gets a truth table (bitset).
- Used for: `function` (outputs), `three_state`, `when` conditions, `ff`/`latch`
  `next_state`/`data_in`/`clocked_on`/`enable`/`clear`/`preset`, `statetable` rows,
  `power_down_function`.
- Derived data: unateness of each arc whose `timing_sense` is missing (positive if
  f(x=1) ≥ f(x=0) for every assignment of the other inputs); clock pins, data pins,
  async pins, and output-to-state mapping for registers; register class
  (edge-triggered, level-sensitive, master–slave via `clocked_on_also`); constant
  outputs under case analysis.
- Banks (`ff_bank`, `latch_bank`) expand per bit with bus pins.

How STA-012 builds it:
- `liberty::Function` (`src/liberty/function.hpp`): precedence, from the Liberty
  2020.09 reference, is inversion, then XOR, then AND, then OR, left to right; names
  that start with a digit are quoted (`"1A"`). Equal subexpressions share a node.
  `unateness` enumerates up to 20 variables (beyond that a used variable counts as
  non-unate); compiled pins keep a truth table when the function has at most 16.
  Three-valued `evaluate` answers constant outputs under case analysis.
- Every expression is checked when its cell is complete: a syntax error is
  STA-LIB-014; a name that isn't a pin, state variable or internal node (or pg pin,
  for `power_down_function`) is STA-LIB-015; a malformed ff, latch, bank or statetable
  is STA-LIB-016.
- `StaLibSequential` holds `ff`, `latch` and `statetable` groups (no separate
  statetable class); a bank of N bits gives N, `IQ[0]`…, with bus, bundle and bank
  names in its expressions, and in its bus pins' functions, replaced by the bit.
- Pins get `register_clock`/`_data`/`_clear`/`_preset`, `state_variable`/
  `state_inverted` and `clock_gate_role`; cells get `register_class` (the first ff or
  latch decides) and `clock_gating`. `StaLibMode` holds `mode_definition`.
- Inference: a combinational arc without `timing_sense` gets the function's
  unateness in the related pin, counting only assignments where the arc's `when`
  holds (libraries split non-unate XOR and MUX-select arcs this way), and through a
  latch's `data_in` when the function is the latch's state; `timing_sense_inferred`
  marks it. An arc whose function doesn't depend on the pin keeps `NONE`.

#### 5.1.4 CCS timing (STA-013)

- `output_current_rise/fall` → `vector(template) { reference_time; index_1 (input
  transition); index_2 (output cap); index_3 (time); values (current) }`, stored per arc
  and output edge as a grid of (slew, cap) → (time[], current[]).
- Receiver capacitance: pin-level `receiver_capacitance` groups and arc-level ones
  inside `timing`, each with `receiver_capacitance1_rise/fall` and
  `receiver_capacitance2_rise/fall` tables.
- `normalized_driver_waveform` and `driver_waveform_rise/fall` (library and pin level).
- A load option skips CCS data (`sta_read_liberty -skip ccs`) to save memory.

How STA-013 builds it:
- `output_current_rise/fall` become one `StaLibTable` per arc and edge. Each
  `vector` gives one input transition and one load (the template's non-time
  variables; one or two of them) and its times; the table's `index_1` and
  `index_2` are the sorted grid those values make, and point `i * n2 + j` keeps
  its `reference_time` and its slice of the packed `times` and `currents`
  (`vector_offsets`, n + 1 entries). Vectors may come in any order; a grid point
  without one is an empty slice, and two at one point are an error.
- Receiver capacitance inside a timing group is an arc table (values in farads);
  a pin's `receiver_capacitance` groups give tables whose parent is the pin, each
  keeping its group's `when` (checked like any expression).
- `normalized_driver_waveform` tables are the library's `driver_waveforms`,
  named by `driver_waveform_name` (empty for the default); a pin's
  `driver_waveform`, `driver_waveform_rise` and `driver_waveform_fall` must name
  one. `CompiledLibrary::driver_waveform` resolves a pin's, falling back to the
  default.
- The builder's `BuildOptions::skip_ccs` drops all of it while parsing and
  records `ccs` in `StaLibrary.skipped`; STA-017 gives it the `-skip ccs` flag.
- Test data: `sta_tt_0p9v_ccs.lib` is the synthetic library plus CCS. Its
  vectors are triangles whose trapezoid sum is exactly C_load·VDD, so the
  charge test needs no tolerance beyond rounding.

#### 5.1.5 LVF and Liberty OCV (STA-014)

Checked against the Liberty 2020.09 reference and user guide (RES-01):

- **LVF tables** in a timing group: `ocv_sigma_cell_rise/fall`,
  `ocv_sigma_rise/fall_transition`, `ocv_sigma_rise/fall_constraint`, and for retain
  arcs `ocv_sigma_retaining_rise/fall` and `ocv_sigma_retain_rise/fall_slew`. Each
  names an ordinary `lu_table_template` (so it can be 1-, 2- or 3-D, or scalar) and
  holds one-sigma absolute offsets from the nominal table. `sigma_type` is `early`,
  `late` or `early_and_late`, **default `early_and_late`**; a timing group may have one
  table of each kind per sigma type.
- **Moment-based LVF** uses the same suffixes with `ocv_mean_shift_`, `ocv_std_dev_`
  and `ocv_skewness_` (cell, transition, constraint, retaining and retain-slew kinds).
  Skewness is defined as the cube root of the third central moment, so it is in **time
  units**, not a dimensionless coefficient (§5.9.4 relies on this).
- **AOCV:** `ocv_table_template` has `variable_1` (required) and optional `variable_2`,
  each `path_depth` or `path_distance` (different if both); distances are in the
  library's `distance_unit`. `ocv_derate(name)` groups, at library or cell level, hold
  one or more `ocv_derate_factors(template)` tables (scalar, 1-D or 2-D) with
  **required** `rf_type` (`rise`, `fall`, `rise_and_fall`), `derate_type` (`early`,
  `late`) and `path_type` (`clock`, `data`, `clock_and_data`); a missing one is an
  error. A later `ocv_derate` with the same name replaces the earlier. A cell uses the
  group named by its `ocv_derate_group`, else the library's `default_ocv_derate_group`;
  a cell-level `ocv_derate` applies only to that cell.
- **`ocv_arc_depth`** (library, cell or timing group; default 1.0; the most specific
  wins) is the logic depth an arc contributes to `path_depth` (§5.9.2).
- **Distance derating of LVF sigma:** a cell's `ocv_derate_distance_group` (else the
  library's `default_ocv_derate_distance_group`) names an `ocv_derate` group whose
  tables are indexed by `path_distance` only; it scales the cell's delay and its sigma (§5.9.3).

How STA-014 builds it:
- An LVF group keeps its base kind and gets a `statistic`: `ocv_sigma_cell_fall`
  is a CELL_FALL table with statistic SIGMA, so every statistic shares the
  nominal table's kinds and code. `CompiledArc::table(kind)` is the nominal
  table; `CompiledArc::variation(kind, statistic, late)` is the one with that
  sigma_type, else the early_and_late one. A timing group with two tables of one
  kind, statistic and sigma_type is an error. The reference leaves `sigma_type`
  out of constraint tables; there it is counted as unsupported and ignored, not
  an error, so libraries that set it still load.
- `ocv_derate` groups are `StaLibOcvDerate` objects under the library or, for a
  cell-level group, the cell; their `ocv_derate_factors` are StaLibTable (kind
  OCV_DERATE_FACTORS, values without unit, distances in metres). A missing
  `rf_type`, `derate_type` or `path_type`, an empty group, or an axis other than
  `path_depth`/`path_distance` is an error; a later group of the same name in the
  same place replaces the earlier.
- A cell's `ocv_derate_group` names one of its own groups, else a library one;
  with no name it gets `default_ocv_derate_group` (a cell-level group is used only
  when the cell names it). The same for the distance group, whose tables must be
  indexed by `path_distance` alone. Names that resolve to nothing are errors.
  `CompiledCell::ocv_derate`/`ocv_derate_distance` hold the result.
- `CompiledOcvDerate::factor(rise, late, clock, depth, distance)` picks the
  matching table that is most specific (rise or fall beats rise_and_fall, then
  clock or data beats clock_and_data) and looks it up clamped to its indexes.
- `CompiledArc::ocv_arc_depth` is the timing group's, else the cell's, else the
  library's (default 1).
- Test data: `sta_tt_0p9v_ocv.lib`, the synthetic library plus LVF tables (each a
  fixed fraction of its nominal table; separate early and late cell_fall; moment
  tables on INV_X2) and AOCV groups in closed form (`sta_tt_0p9v_ocv.json`).

#### 5.1.6 Noise data (STA-015)

- CCS noise: `ccsn_first_stage` / `ccsn_last_stage` (in pins or timing groups:
  `is_needed`, `is_inverting`, `stage_type`, `miller_cap_rise/fall`, `dc_current`
  (input V × output V → I), `output_voltage_rise/fall` vectors, and
  `propagated_noise_high/low` vectors), plus pin-level `input_ccb` / `output_ccb`.
- Legacy noise: `noise_immunity_low/high/above_high/below_low`,
  `hyperbolic_noise_*`, `steady_state_resistance_*`,
  `steady_state_current_high/low/tristate`.
- Stored as raw tables for the SI engine (§5.10) to use.

How STA-015 builds it:
- Each `ccsn_first_stage`, `ccsn_last_stage`, `input_ccb` and `output_ccb` is a
  `StaLibCcsnStage` under its pin or arc (two parents, so numeric tokens). Its
  `dc_current` is an ordinary 2-D StaLibTable in amperes; its
  `output_voltage_rise/fall` and `propagated_noise_high/low` vectors are packed like
  CCS output current (§5.1.4) into `voltages`. The packer takes one to three grid
  axes: propagated noise has height, width and load, with its times in `index_4`,
  so templates hold four variables (only vector tables may use the fourth).
- A stage with `is_needed` (true by default) needs `is_inverting`. A first stage or
  input CCB on an output pin, or a last stage or output CCB on an input pin, is an
  error (inout takes either). A timing group's `active_input_ccb`,
  `active_output_ccb` and `propagating_ccb` must name CCBs of the cell.
- Legacy noise tables (noise immunity, propagated noise height and width,
  steady-state current) are arc tables of their own kinds, in volts, seconds or
  amperes; `steady_state_resistance_*` and `tied_off` are arc fields;
  `hyperbolic_noise_*` are pin fields of three coefficients (SI). A `tied_off`
  timing group needs no related pin and may hold only the I-V curve of the level its
  pin is tied to. Polynomial forms (`orders`, `coefs`) are counted as unsupported.
- `BuildOptions::skip_noise` leaves all of it out and lists `noise` in `skipped`.
- The compiled model gives each pin and arc its `ccsn_stages` (`CompiledCcsnStage`,
  `table(kind)`), each pin its `hyperbolic_noise` and `ccb(name)`, and each arc its
  steady-state resistances and CCB references. `TableArgs` gains input/output
  voltage and noise width/height.
- Test data: `sta_tt_0p9v_noise.lib`, the synthetic library plus CCSN stages on
  every pin, timing-level stages, CCB references and legacy data in closed form
  (`sta_tt_0p9v_noise.json`). Nangate45 has no noise data, so there is no bench;
  SKY130's CCS-noise libraries (§7.3a) are the real-world check once STA-080 builds
  them.

#### 5.1.7 Multi-voltage attributes (STA-016)

`voltage_map`; `pg_pin { voltage_name; pg_type (primary_power/ground, backup_*,
internal_*, nwell, pwell, deepnwell, deeppwell); std_cell_main_rail; related_bias_pin }`;
`is_level_shifter`, `level_shifter_type`, `input_voltage_range`, `output_voltage_range`,
`level_shifter_data_pin`, `level_shifter_enable_pin`; `is_isolation_cell`,
`isolation_cell_data_pin`, `isolation_cell_enable_pin`, `is_clock_isolation_cell`;
`always_on`; `switch_cell_type`, `switch_pin`; `retention_cell`; `power_down_function`;
`related_power_pin`, `related_ground_pin`, `input_signal_level`,
`output_signal_level`.

How STA-016 builds it:
- `voltage_map` entries are `StaLibVoltage` objects (a name given twice is an
  error); each pg_pin's `voltage` is its `voltage_name`'s, and a `voltage_name`
  or signal level the map lacks is an error.
- Each pin's `power_pin` and `ground_pin` reference its rails: the pg_pin its
  `related_power_pin`/`related_ground_pin` names, else the cell's only
  primary_power/primary_ground pg_pin (none when there are several). Names that
  aren't pg_pins of the cell, and `related_bias_pin`s that aren't wells, are
  errors. pg_pins are created before pins so the references can be set.
- `pg_function` may name pg_pins; it and `switch_function` and
  `isolation_enable_condition` are checked like the other expressions.
- Compiled: `CompiledCell::pg_pins` (with voltages), `rail_voltage(pin, power)`,
  the cell and pin flags, and `CompiledLibrary::voltage(name)`.
- Test data: `sta_tt_0p9v_mv.lib`, the synthetic library on VDD (0.9 V) and VDDL
  (0.7 V) plus a backup supply and wells, with LH, HL and enable level shifters,
  isolation and clock-isolation cells, a header switch, a retention flip-flop, an
  always-on buffer and a back-biased inverter.

#### 5.1.8 Library store and commands (STA-017)

- `sta_read_liberty ?-corner c? ?-min|-max? ?-skip {ccs noise lvf}? files…` parses in
  parallel (one task per file, each into an in-memory build list), then creates the
  objects in one batch per library, in file order. It returns the `sta_library:` tokens.
  A library name that's already loaded is replaced (the old `StaLibrary` is deleted),
  with a warning, and everything bound to it is dirtied.
- A `StaLibrary` exists once and corners reference it: the same file loaded for two
  corners is parsed once.
- Users browse libraries with the generated commands (`get_sta_lib_cells`,
  `get_sta_lib_pins -of`, `get_properties $arc .tables.values`). `sta_report_lib
  ?-cells pattern? ?-unsupported? lib` prints a formatted summary. Inside the SDC
  interpreter, `get_libs`, `get_lib_cells` and `get_lib_pins` return the same tokens.
- Cell lookup per corner follows `link_libraries` order (default: load order). For
  multi-voltage designs, one cell name may resolve to several libraries; the voltage
  decides (§5.11.4).

How STA-017 builds it:
- `liberty::build_files` builds each file as one executor task (no session), results
  in file order, so any thread count gives the same objects, order and tokens;
  `load_libraries` then checks every build (all files' errors together; a library name
  twice in one call is STA-LIB-011), deletes loaded libraries of the same names
  (warning STA-LIB-017; the listener dirties whatever used them) and creates the new
  ones in file order. `-verbose` reports each attribute STA doesn't model as info
  STA-LIB-018 (one per attribute and library, with its count); without it they are
  only counted, for `sta_report_lib -unsupported`.
- `-skip lvf` (`BuildOptions::skip_lvf`) drops the LVF tables and keeps AOCV.
- Messages are printed by the proc after the command runs (`sta::_print_messages`).
- `-corner`, `-min` and `-max` need `StaCorner` and come with STA-040; `get_libs`,
  `get_lib_cells` and `get_lib_pins` are SDC interpreter commands and come with
  STA-031.

### 5.2 Netlist adaptor (STA-020)

Layout Engine holds the one complete connectivity model, and `FlatNetlist` is built on it
(STA-023): `FlatNetlist::link()` asks its connectivity snapshot (LE-13, §3.6) which net
each segment is on, and that net's canonical occurrence and name, the one `NetParasitics`
uses. STA merges no nets itself. What it adds is the Liberty cell and arcs of each leaf,
the pins a cell has and the netlist doesn't, the names, and an order that following an
edit can keep: the snapshot's own indices hold deleted objects' places until it is built
again. The snapshot is dropped after the link, because Layout Engine copies one that is
held when an edit ends. A test compares the two on random hierarchies and after random
edits (`Netlist.NetsAreLayoutEngines`, `Netlist.FollowsRandomEdits`).
Linking 1M cells takes 1.9 s with 8 threads and 2.1 s with 2, against 2.3 s when STA merged
the nets itself; Layout Engine keeps the snapshot, about 185 MB, for the next to ask.

- **Top design.** `sta_bind ?-top design_token?`. The default is the current Layout's
  Design, else the current Schematic's. It needs a Schematic: a DEF-only design has no
  logical connectivity in LE (the user reads Verilog first).
- **Leaf rule** for an Instance with reference Design D (using corner 0's link
  libraries):
  1. D's name matches a Liberty cell → leaf, even if D has a stub Schematic;
  2. else D has a Schematic with ≥ 1 Instance → hierarchical, descend;
  3. else → black box (`STA-LNK-003` warning). Its pins get no arcs and are reported by
     `sta_audit`.
  A placeholder instance (`rtl_text`, no `reference_design`) is an error unless
  `-allow_black_boxes` is given.
- **Flattening.**
  - Depth-first from the top Schematic builds `HierInstance { parent, le::InstanceId,
    name, design }` for hierarchical occurrences, and
    `FlatInstance { hier_parent, le::InstanceId, cell_binding, first_pin, pin_count }`
    for leaf occurrences.
  - A leaf gets one `FlatPin` per Liberty signal pin, whether or not the DB has a Pin for
    it, so unconnected outputs keep their arcs. Each `FlatPin` stores its `le::PinId`
    when there is one, its Liberty pin index, its net and its direction.
  - Top ports become `FlatPin`s with a `le::PortId`.
  - DB pins named like a Liberty `pg_pin` are left out of the graph but recorded for UPF
    supply connectivity.
- **Nets.** Layout Engine merges them: through each hierarchical Pin ↔ child Port pair (by
  name; bus bits use its bracketed bit names `A[3]`; a Port that says no Net is on the one
  of its name) and by `joined_to`. The Designs with a netlist that a Liberty cell stands
  for are given to it as leaves. A flat net
  is named after its highest-level segment, of those a port's before another, then the
  first by name, as LE does, and keeps its other names as aliases.
- **Name indexes.** Full hierarchical name → flat instance, pin or net, built lazily (on
  the first SDC query or API lookup), each kind apart, as an order of indexes that is
  searched, not a copy of the names. Wildcard patterns scan, narrowed by any literal
  hierarchical prefix. Names are unescaped, as LE stores them. A pattern's backslash
  escapes are removed before matching, except those escaping `*` or `?`.
- **Mapping back.** Flat instance → (path of `le::InstanceId`s); `le::InstanceId` →
  flat instances (a uniquified netlist gives one; otherwise several). A Placement maps to
  its flat instance through `Placement.name` (a hierarchical path) in the name index,
  falling back to `Placement.instance` at the top level. Where it is, for AOCV
  distance, is read from the Placement, so that a move doesn't link again.
- **Occurrence references.** Objects store netlist references as LE-4 occurrence
  references (the instance path of `le::InstanceId`s plus the object id). The flat
  netlist converts between them and flat ids in O(path depth) through a hash of
  (parent flat instance, `le::InstanceId`).
- Checks reported once per link: unconnected inputs, multiple drivers (allowed for
  three-state nets; an error otherwise), nets with no driver, pin-name mismatches
  between Liberty and the DB.

How STA-020 builds it:
- `netlist::FlatNetlist` (`src/netlist/`), made by `FlatNetlist::link` under a
  view and immutable afterwards. Until corners exist (STA-040), "corner 0's link
  libraries" are every loaded library in load order, the first with the cell
  winning.
- `sta_bind -top` and `-allow_black_boxes` are user inputs, saved with the design:
  StaAnalysis's `top` and the option `link_allow_black_boxes`. The engine relinks
  lazily (`Engine::netlist(view)`) when a netlist class, Placement, library or
  link option changed, or the default top (the current Layout's or Schematic's
  design) changed. Relinking is full, but for changes at the top (next).
- Pins connected elsewhere, and cells, nets and Pins added at or deleted from the end of
  the top Schematic, are followed: `FlatNetlist::follow()` gives a netlist equal to a new
  link that shares what didn't change with the last one. It gives none for anything else
  (another block's inside, a port, a name taken twice, a deletion in the middle), which
  links again.
- Numbers are in one order: the top's ports, then leaves as the walk meets them; blocks'
  nets first and the top's own last. So what is added at the end of the top gets the last
  numbers and nothing else gets another one.
- An instance that gets another cell `alike()` (the same pins, functions and arcs,
  other numbers) doesn't link again: the netlist keeps the cell it was linked with
  as the leaf's `shape`, and `netlist::LeafCells` beside it has each leaf's cell now
  (`FlatNetlist::follow()`, `Engine::leaf_cells()`).
- Black boxes are leaves with no cell: their pins come from the database Pins,
  with the Pin's direction or the design's Port's.
- A hierarchical instance's Pins are `HierPin`s: each is on a flat net and has a
  name, for SDC, but no graph vertex.
- Ids: STA-LNK-001 (nothing to link), 002 (placeholders), 003 (black box), 004
  (unconnected input), 005 (several drivers; reported as an error, the link still
  succeeds), 006 (no driver), 007 (pin not in the cell), 008 (hierarchical pin with
  no port), 009 (recursive design), 010 (summary).
- Wildcards: `*` and `?` match `/` too (Tcl `string match` over the full name);
  SDC's `-hierarchical` rules are STA-031's. A glob with no unescaped wildcard
  is an exact lookup.
- The Placement test makes its Placements directly (no LEF/DEF fixture with
  hierarchical names yet); the mapping code is the same for a DEF read.

### 5.3 Timing graph (STA-021, STA-022)

- **Vertices.** One per `FlatPin`; a bidirectional pin gets two (a load side and a
  driver side). Input ports are driver vertices (startpoints); output ports are load
  vertices (endpoints).
- **Edges.**
  - Cell arcs: one edge per Liberty `ArcSet` of a leaf, from `from_pin` to `to_pin`,
    holding the corner-0 arc set.
  - Net arcs: one edge from each driver to each load of a flat net.
  - Check arcs (setup, hold, recovery, removal, skew, non-seq, nochange, MPW) are kept in
    a separate per-vertex list on the constrained pin, so propagation never walks them.
  - Latch D→Q edges are flagged.
- **Per-corner arc binding.** Each corner binds each flat instance to its own LibCell.
  Arc sets are matched to corner 0's by key (`from`, `to`, `timing_type`, `when` text,
  `timing_sense` for delay arcs). A missing arc in a corner disables the edge there, with
  `STA-GRF-004`.
- **Storage.** CSR adjacency (in and out) plus an overflow list for incremental
  insertions and tombstones for deletions. It is compacted on a full rebuild or when the
  overflow exceeds 5 % of edges.
How STA-021 builds it:
- `graph::TimingGraph` (`src/graph/`), built from a linked netlist; the engine
  patches it for a netlist that follows the last one, and else builds it again (§5.12.2).
- A bidirectional pin's two vertices are its load side (net edges in, arcs out)
  and its driver side (arcs in, net edges out); an inout top port the same.
- Every Liberty timing group with a related pin is one edge (`TBUF`'s
  three_state_enable and three_state_disable are two). `max_clock_tree_path`,
  `min_clock_tree_path` and `retaining_*` make neither an edge nor a check. A check
  with no related pin (`min_pulse_width`, `minimum_period`) has no related vertex.
- The latch D→Q flag marks combinational arcs of latch cells, except those of
  integrated clock-gating cells (which hold a latch, but whose clock goes
  straight through) and those from a clock pin.
- Until corners exist (STA-040), `bind_corners` takes each corner's library list;
  the engine has one corner, the netlist's binding. `STA-GRF-003` (cell missing in a
  corner) joins `STA-GRF-004`; both are reported once per cell, not per instance.
- Compaction also counts tombstones toward the 5 %.

How STA-022 builds it:
- `TimingGraph::levelize(disabled, messages)`. Loops are broken in passes: each
  pass finds the strongly connected components left and breaks one edge in each,
  until none is left (two loops through one vertex take two passes). The breaks
  are `loop_breaks()` and STA-GRF-005, for `sta_audit` (`loop`).
- The user's disabled edges come in as a per-edge mask, so a `set_disable_timing`
  that breaks a loop is respected; until STA-033 the tests pass the mask
  themselves. Relevelizing (after a change of disables) clears the old breaks.

- **Levelization** (STA-022) uses Kahn's algorithm over delay edges (not check arcs,
  latch D→Q or loop-breaking edges). Levels are the longest path from sources. Vertex
  lists are bucketed per level for parallel propagation.
- **Loops.** Iterative Tarjan SCC on the combinational graph. Each SCC is broken by
  disabling a deterministic edge (the lowest-id edge entering the lowest-id vertex of the
  cycle), recorded and reported by `sta_audit`. A user's
  `set_disable_timing` that already breaks the loop takes precedence.

### 5.4 SDC (STA-030…036)

#### 5.4.1 Evaluation architecture (STA-030)

SDC is Tcl, and LE already owns `get_pins`, `get_nets` and `get_ports`. So:

1. Each **mode** gets its own Tcl interpreter, created from the proc layer with
   `interp create ::sta::sdc_<mode>` (a full interpreter, so `source`, `set`, `expr`,
   `foreach` and `proc` work).
2. Every SDC command name in the core's command table is
   `interp alias`ed in that interpreter to `::sta::_sdc_dispatch <mode> <name>`. That
   proc calls the SWIG function `sta_sdc_exec_cmd(mode, cmdline)` with
   `[list $name {*}$args]`, and turns a failure (status code plus `sta_last_error_cmd`)
   into a Tcl error.
3. In the core (no Tcl): `sdc::CommandTable` maps a name to
   `{ArgSpec, handler(ParsedArgs&, SdcContext&) → std::expected<std::string, Error>}`.
   A handler validates, resolves objects through the engine's name index, and creates,
   updates or deletes constraint objects (§3.5) through the `le::WriteView` in its
   `SdcContext`. Query commands (`get_pins`, `all_registers`, …) only read. The C++
   Tcl-list codec (`util/tcl_list`) splits `cmdline` and object-list arguments.
   GoogleTest can therefore run any SDC command as `exec(sdc, "create_clock -period 1
   [get_ports clk]")` on a test session, given already-substituted arguments.
4. `sta_read_sdc ?-mode m? ?-echo? ?-continue_on_error? file` sources the file in the
   mode's interpreter (a `.gz` file is decompressed first, as other SDC readers do). It is one LE command, so the whole file is **one undo step**, and
   each SDC command's `WriteView` joins that step. On error, it reports the file and
   line from `-errorinfo` and fails, and LE rolls the whole file back (all or nothing).
   With `-continue_on_error`, SDC commands that fail are reported and skipped and the
   rest is kept; a command that isn't SDC's always stops the file. `sta_sdc_eval ?-mode m? script` runs a script there interactively, one undo
   step per call.
   The flat netlist is linked before the step opens, so SDC object queries never need
   an LE view while the write is open.
5. The same mechanism serves UPF (§5.11.1) with its own command table.

How STA-030 builds it:
- `src/sdc/`: `args` (the parser), `command_table` (`CommandTable`, `SdcContext`,
  `exec`, `sdc_commands()`), `general` (the general commands). Message ids STA-SDC-001…020 (`MESSAGES.md`).
- The interpreters are `sta_sdc_<mode>`; an unknown command is routed through the
  table too (`unknown` is an alias), for its error with the file and line. The dispatcher passes the file's `sdc_version` with each command,
  so the option-version warning applies from the line that sets it.
- `StaMode` keeps the units as SI scales, `hierarchy_separator`, `current_design`
  (a Design reference), `current_instance` (a full name with `/`), `sdc_version`,
  `sdc_files` and `last_sequence`, the counter `SdcContext::next_sequence` takes
  constraint sequence numbers from. `constraint_class()` in `schema_ext.py` is the
  pattern for STA-032…035: `mode` parent, `source`, `sequence`, no generated create
  command, and a line in `incremental::is_constraint_class`.
- `sta_read_sdc` links the design before the file runs (when there is one), so a
  design-free SDC (units only) also reads.

#### 5.4.2 Argument parsing

- An `ArgSpec` lists flags (`-name` + value type: string, float, int, list, object list,
  or flag), positional arguments, required ones, mutually exclusive groups, and
  repeatable flags (`-through`, `-group`).
- A flag may be abbreviated to any unique prefix (as STA tools allow); an ambiguous
  prefix is an error.
- Values are in the mode's user units (`set_units`); the parser converts them to SI.

#### 5.4.3 Objects (STA-031)

- Commands: `get_cells`, `get_pins`, `get_ports`, `get_nets`, `get_clocks`, `get_libs`,
  `get_lib_cells`, `get_lib_pins`, `all_inputs`, `all_outputs`, `all_clocks`,
  `all_registers`, `current_design`, `current_instance`. Options, SDC's only:
  `-hierarchical`, `-hsc`, `-regexp`, `-nocase` and `-of_objects` (cells, nets, pins)
  on the `get_*` commands; `-level_sensitive`, `-edge_triggered`, `-clock`,
  `-rise_clock`/`-fall_clock`, `-cells`, `-data_pins`, `-clock_pins`,
  `-slave_clock_pins`, `-async_pins`, `-output_pins`, `-master_slave` and
  `-no_hierarchy` on the `all_*` ones.
- A `get_*` command with no pattern means `*`. Bus bits use Verilog names in braces
  (`{d[3]}`). Hierarchy separators may be `/` (default), `@`, `^`, `#`, `.` or `|`, set
  by `set_hierarchy_separator` or per command by `-hsc`.
- **Implicit objects.** SDC lets a constraint name an object without a `get_*` command
  and leaves the lookup order to the tool. STA's order, per argument: ports, then pins,
  then cells, then nets, after clocks for `-from`/`-to`/`-clock` arguments that take
  them. A name matching objects of two kinds uses the first and warns. Each command's
  order is listed in `COMMANDS.md`.
- `-hierarchical` matches the pattern against each object's name relative to every
  hierarchy level, as in the SDC spec. Without it, a pattern is a path from
  `current_instance`.

How STA-031 builds it:
- `src/sdc/objects`: `ObjectRef` (a leaf or hierarchical cell, a leaf or
  hierarchical pin, a port, a net segment, a library, library cell or library pin,
  as indices into the linked netlist and the compiled libraries), `token`/`resolve`
  to and from LE tokens, `objects()` for constraint arguments (tokens or implicit
  names).
- A net is returned per segment (its name at each level), so `get_nets -hier n1`
  finds every level's `n1`; constraints map a segment to its flat net.
- A glob's `*` stays within one hierarchy level unless `-hierarchical`; `-regexp`
  may cross levels. `get_ports` always means the top's ports.
- Moved to STA-032, which makes clocks: `get_clocks`, `all_clocks` and
  `all_registers -clock/-rise_clock/-fall_clock`. Not done: `all_registers -slave_clock_pins` and `-no_hierarchy`
  (no test library has master-slave cells; add with one).
- Measured (AES_1, 16.5k instances, Nangate45): an exact `get_cells` or `get_ports`
  takes about 10 µs, token formatting included.

How STA-032 builds the clock group:
- `src/sdc/clocks.cpp` (commands), `src/model/constraints.cpp` (create and update
  checks, so `update_sta_clock` refuses what `create_clock` refuses), and the
  classes in `schema_ext.py`'s `_clock_classes`, with `_targets()` giving each
  class its target fields (clock names, Pin/Instance/Net occurrence lists, Port
  lists, and the objects' names).
- Clocks are referenced by name from other constraints (STA-036 resolves names when
  compiling; a deleted clock leaves names that are reported then).
- `StaClockGroups` keeps its groups as one Tcl list of clock names per group (a
  `groups` string list), not child `StaClockGroup` objects: the generated commands
  of a child class would collide with the parent's (`get_sta_clock_groups`).
- A generated clock's period and waveform are derived when it is made if its master
  is known; STA-060 derives them again when compiling (the master may change).
- `get_clocks` and `all_clocks` are here; `all_registers -clock/-rise_clock/-fall_clock`
  needs clock propagation and moves to STA-060.

How STA-033 builds the I/O and environment group (`src/sdc/io.cpp`,
`src/sdc/constraint_util.hpp`), and the choices SDC leaves to tools (RES-01):
- Rise/fall and min/max splitting (`STA_PUT_SPLIT`): a setting replaces, in older
  objects on the same objects, only the (rise|fall) × (min|max) cases it covers; what
  is left of an older object is kept as the fewest objects, with its own source and
  sequence.
- `set_input_delay`/`set_output_delay` without `-add_delay` replace the objects'
  delays relative to every clock; with it, only those relative to the same clock
  edge (`-clock`, `-clock_fall`, `-level_sensitive`).
- I/O delays and `set_ideal_network`, which would add up where they overlap,
  are replaced object by object (`STA_PUT_EACH`): an older one
  loses the objects the new one names and keeps the others, in constraints of at most 128
  objects, so that undo doesn't keep a copy of a long list for every command. For the other classes
  overlapping lists stay as they were given, and the later one wins on each object.
- What is kept of a replaced constraint loses objects that are gone (STA-SDC-060): the
  database makes no object that refers to one.
- `set_load -pin_load` and `-wire_load` are separate settings (neither flag: the
  port's total external load).
- `set_driving_cell` checks the cell and pins against the loaded libraries when it
  runs; `-cell` is accepted as the older name of `-lib_cell`, and `LIB/CELL` as a
  cell name.
- Design-rule limits are one class, `StaDrvLimit`, with a `kind`; `[current_design]`
  (or the design's name) makes a limit design-wide.
- `set_case_analysis` on objects that already have a case replaces it;
  `set_logic_*` are cases marked `logic`.
- `set_timing_derate` with the same options and objects replaces the earlier derate;
  an `-increment` replaces nothing: each adds to the base (§5.9.1).

#### 5.4.4 Per-mode constraint model

Every constraint is an object of a class in §3.5.2, a child of its `StaMode`. The engine
compiles them into a per-mode `CompiledSdc` (STA-036), which propagation uses. Together
they hold:

- clocks (name, period, waveform edges, sources, generated-clock spec, `-add`,
  propagated flag, latencies, uncertainties, transitions, comment, virtual);
- inter-clock uncertainties, clock groups and `set_sense` settings;
- input/output delays (pin, clock, `-clock_fall`, rf, min/max, value, `-add_delay`,
  `-network_latency_included`, `-source_latency_included`, `-reference_pin`,
  `-level_sensitive`);
- exceptions; path groups; case values; disabled arcs; data checks; clock-gating checks;
- port loads, drives, driving cells, input transitions, fanout settings, resistances;
- timing derates; DRV limits; operating conditions; wire-load settings;
  `set_voltage` values; ideal networks, latencies and transitions; min pulse width;
  max time borrow; units; hierarchy separator;
- MV records (voltage areas, level-shifter strategy and threshold); power and area
  limits (record only).

Objects hold occurrence references (LE-4), which survive a re-link; the compiled form
holds flat ids and is rebuilt on a re-link. Each object keeps its `source` (`file:line`)
and `sequence` for reports, priorities and `sta_write_sdc`.

Commands that set a value on objects that already have one (a second `set_load` on a
port, `set_input_delay` without `-add_delay`) update the existing object rather than
adding one, so the database always holds the effective constraints. Commands that
accumulate (`-add_delay`, `-add` clocks, exceptions) add objects.

#### 5.4.5 Command coverage

All SDC 2.2 commands (the June 2024 version, which adds `set_clock_jitter` and a few
options to 2.1), and nothing else: no command or option that SDC doesn't define.
A script written for another tool's own commands isn't SDC and isn't read. Tcl built-ins
(`set`, `expr`, `list`, …) come from the interpreter. Each command's option list follows
SDC 2.2's syntax appendix and earlier versions'; `SdcOnly.CommandsAndOptions` compares the
command table with a fixed list of both, and says which of SDC's options STA doesn't
take yet.

`sdc_version` is a Tcl variable (`set sdc_version 2.2`), not a command: the reader
checks it after the file (1.1 to 2.2 accepted; absent means 2.2) and rejects options
newer than the declared version with a warning.

| Group | Commands | Issue |
|---|---|---|
| General | the `sdc_version` variable, `set_units`, `set_hierarchy_separator`, `current_design`, `current_instance` | STA-030 |
| Objects | `get_*`, `all_*` (above) | STA-031 |
| Clocks | `create_clock`, `create_generated_clock`, `set_clock_latency`, `set_clock_uncertainty`, `set_clock_transition`, `set_propagated_clock`, `set_clock_groups`, `set_sense`, `set_clock_sense` (its name in SDC 1.7 to 2.0), `set_ideal_latency`, `set_ideal_network`, `set_ideal_transition`, `set_clock_gating_check`, `set_max_time_borrow`, `set_min_pulse_width`, `set_clock_jitter` (2.2: `-clock`, `-cycle`, `-duty_cycle`); `create_generated_clock -preinvert` (2.2) | STA-032 |
| I/O and environment | `set_input_delay`, `set_output_delay`, `set_load`, `set_driving_cell`, `set_drive`, `set_input_transition`, `set_fanout_load`, `set_port_fanout_number`, `set_resistance`, `set_max_transition`, `set_max_capacitance`, `set_min_capacitance`, `set_max_fanout`, `set_case_analysis`, `set_logic_zero`, `set_logic_one`, `set_logic_dc`, `set_disable_timing`, `set_data_check`, `set_timing_derate`; 2.2 adds `set_load -rise/-fall` and `set_max_capacitance -clock_path/-data_path` | STA-033 |
| Exceptions | `set_false_path`, `set_multicycle_path`, `set_max_delay`, `set_min_delay`, `group_path` (all `-from/-rise_from/-fall_from/-to/-rise_to/-fall_to/-through/-rise_through/-fall_through`, `-setup/-hold`, `-start/-end`, `-rise/-fall`, `-ignore_clock_latency`, `-comment`; 2.2's `-probe` on `set_max_delay`/`set_min_delay`) | STA-034 |
| Operating conditions, multi-voltage, power, area | `set_operating_conditions`, `set_wire_load_model`, `set_wire_load_mode`, `set_wire_load_min_block_size`, `set_wire_load_selection_group`, `set_voltage`, `create_voltage_area`, `set_level_shifter_strategy`, `set_level_shifter_threshold`, `set_max_dynamic_power`, `set_max_leakage_power`, `set_max_area`; `set_min_porosity` (dropped from SDC 2.2; accepted and ignored with an info message) | STA-035 |

Constraints are edited and deleted with the generated `update_sta_*` and `delete_sta_*`.

Anything else is an error, also with `-continue_on_error`.

**What SDC 2.2 leaves to tools (RES-01).** The specification lists commands and options
only; it defines no timing semantics. STA's choices are therefore its own, documented
in `COMMANDS.md`, and compared with OpenSTA's results as an external program (§7.4):
- the driving-cell delay and `set_drive` slew (§5.7), and exception priority (§5.4.6);
- `set_clock_jitter`: `-cycle` adds to setup and hold uncertainty between edges of the
  same clock a whole number of cycles apart; `-duty_cycle` adds to the uncertainty of
  paths between opposite edges and to the clock's pulse-width checks;
- `create_generated_clock -preinvert` inverts the master before dividing or
  multiplying (`-invert` inverts the result);
- `set_max_delay`/`set_min_delay -probe`: recorded and written back, with a warning that
  it isn't applied, until a public description of its meaning is found;
- `set_timing_derate -min_period`/`-min_pulse_width` scale those checks' required
  values; `-pocvm_subtract_sigma_factor_from_nominal` is recorded and warned about, as
  for `-probe`.

#### 5.4.6 Exceptions model (STA-034; semantics in STA-063)

- An exception = type (false, multicycle setup/hold with `-start/-end`, max delay, min
  delay, group path) + `from`/`to` point sets (pins, ports, cells (= their pins),
  clocks, each with an rf qualifier) + an ordered list of `through` sets.
- **Priority** (STA's choice; SDC doesn't define one) between exceptions of different
  types: false path > max/min delay > multicycle (group_path is orthogonal). Within one type, the more specific wins, scored
  by from-pin (16) + to-pin (8) + through (4) + from-clock (2) + to-clock (1). Ties go to
  the later command.
- Exceptions are compiled per mode into: (a) startpoint-matched states, (b) `through`
  state machines keyed by pin, (c) endpoint matchers.
- How STA-034 builds it (`src/sdc/exceptions.{hpp,cpp}`): `StaException` uses the
  shared enums (`setup_hold`, `rf`) rather than four booleans, and holds `multiplier`
  (multicycle), `value` (max/min delay), `group`/`default_group` (group_path) and
  `probe`. Its `points` children keep each set's role, `through_index`
  and rf. An exception of the same kind, checks, rf and points replaces the earlier one;
  a group_path on the same points replaces any other (a path is in one group).
  `group_path -name` makes a `StaPathGroup` (weight 1) on first use. `kind_priority`, `specificity`, `overrides` and `shape` are the
  priority rule for STA-063.

How STA-035 builds the conditions group (`src/sdc/conditions.cpp`): the six classes of
§3.5.2. `StaWireLoadSetting` is one class for the four wire-load commands (`kind`),
recorded so `sta_write_sdc` writes them back, never used by timing (§5.6.4);
`StaDesignLimit` likewise for power and area. `set_level_shifter_strategy` and
`_threshold` share the mode's one `StaLevelShifterRule`. Library object names are
checked against the loaded libraries when any are loaded, else kept unchecked until the
inputs are compiled. `-analysis_type` is recorded only; `set_min_porosity` is ignored
with STA-SDC-054.

#### 5.4.7 Writer (STA-036)

`sta_write_sdc ?-mode m? file` writes the mode's constraint objects, in `sequence`
order, as canonical SDC 2.2, starting with `set sdc_version 2.2` (fully expanded
object names, one command per line, values in the mode's units). Objects edited with `update_sta_*` are written with their current
values. It must round-trip: `read → write → read → write` gives an identical file, and
timing results are identical.

How STA-036 builds it:
- **Writer** (`src/sdc/writer.cpp`): one writer per class; names come from the
  occurrence references (`format_token`), `get_*` per kind, `[concat …]` for mixed
  kinds; a `set_units` line follows the version; values use `{:.12g}`. Round trip is
  tested on every class (`SdcWriter.RoundTripEveryClass`), after edits, and on three
  ISPD22 SDCs (`tests/tcl/sdc_bench_test.tcl`, with `STA_BENCH_DATA`). Reading real
  SDC showed that collections arrive nested (`[list [get_ports a] …]`): object
  arguments are flattened as Tcl lists.
- **Compiled constraints** (`src/sdc/compiled.{hpp,cpp}`): `CompiledSdc` holds each
  constraint object's targets as flat netlist indices (exception and data-check points
  too) and the clock table. `Engine::compiled_sdc(view, mode)` patches it from the
  constraint changes the listener saw since (re-compiling only the objects named, a
  point's exception, or everything for a change to the mode) and compiles again when
  the netlist is another. STA-060 onwards read it.
- **Invalidation** (`src/incremental/invalidation.{hpp,cpp}`): `invalidation(klass)`
  gives every STA class's scope (clock network, port fanout, edge enables, exception
  cones, checks, delays, rebind, everything, none); a test walks every STA ChangeKlass.

### 5.5 Scenarios (STA-040)

Corners, modes and scenarios are the `StaCorner`, `StaMode` and `StaScenario` objects
of §3.5 (simple inputs), made with the generated `create_sta_corner`,
`create_sta_mode` and `create_sta_scenario` and validated by STA's create checks.
`update_sta_scenario $s -active false` deactivates one; `sta_use_scenarios`
sets the whole active list at once.

- **Corner** (PVT plus extraction): name; libraries (`-libraries`, or separate
  `-early_libraries`/`-late_libraries`, in `link_libraries` order; `liberty_read
  -corner c` adds to them); process, voltage, temperature; supply-net voltage overrides
  (`create_sta_supply_voltage -corner c -supply VDD -voltage 0.72`); RC corners for
  early and late; OCV files (§5.9).
- **Mode**: name; SDC files (constraint objects and one interpreter); UPF power state
  (§5.11.3).
- **Scenario**: mode × corner, with its analyses (`-setup`, `-hold`, `-drv`, `-crosstalk`,
  `-noise`) and an active flag.
- With no scenario defined, `default` mode, corner and scenario are created on first
  use, so a single-corner flow needs none of these commands.
- **Data layout.** Per-scenario arrays are indexed `[scenario][vertex or edge]`. A
  vertex's work in a propagation task loops over active scenarios, for cache locality.
  Edges are disabled per mode (bitset); cells are bound per corner; delays and slews are
  per scenario. Sharing delay calc between scenarios with equal (corner, relevant mode
  settings) is a later, benchmark-driven optimization (STA-140).
- Commands: the generated `create_`, `update_`, `delete_` and `get_sta_corners`,
  `…_modes`, `…_scenarios`, `…_supply_voltages`; `current_sta_mode` and
  `current_sta_scenario` (which scenario computed properties read, §3.5.3; LE-8); `sta_use_scenarios`;
  `sta_show_scenarios`. A mode or corner that a scenario uses can't be deleted (STA's
  delete check refuses it, LE-6).

How STA-040 builds it:
- `src/model/scenario.{hpp,cpp}`: defaults, lookups, `ensure_scenarios` (the default
  mode, corner and scenario, made by whatever times first: `sta_use_scenarios`
  now, `sta_run` from STA-060), `use_scenarios`, `corner_libraries`
  and the checks (`STA-SCN-001`…`003`). `sta_show_scenarios` makes nothing: with no
  scenario it says what timing would make.
- A corner's libraries are names (libraries aren't saved): an empty list is every
  loaded library in load order. `update_sta_corner -library_names` (or
  `-early_library_names`/`-late_library_names`) lists them; `liberty_read` returns the
  libraries it read (STA-018).
- `Engine::corner_binding(view, corner, late)` binds the graph to a corner's early or
  late libraries (§5.3's `bind_corners`), cached until the graph, the compiled
  libraries or the corner's library list change.
- The change tracker flags `scenarios_changed`; corners and supply voltages invalidate
  as `rebind`, scenarios as `everything` (§5.12).
- RC corners are named the same way, resolved by `model::rc_corner` (STA-041):
  `rc_corner` for early and late analysis, the usual case, or `rc_corner_early` and
  `rc_corner_late` when they differ (an unset late one is the early one). Both forms on
  one corner is an error (`STA-SCN-011`). With no name, the only RC corner is used; with
  no RC corners, nets have pin loads only (§5.6.4); with several, delay calculation
  fails (`STA-SCN-010`) instead of timing without RC. `sta_show_scenarios` shows each
  corner's early and late RC corners, and which are defaults, ambiguous or missing.
- Defaults are the schema's (`default=`, applied by the generated `create_` and data
  structs since layout_engine #463): process 1, temperature 25 C, every analysis on
  but `crosstalk`/`noise`, active. A corner's `voltage` is optional, unset meaning the
  libraries' own (`update_sta_corner -voltage {}` unsets it); the `rc_corner` fields
  likewise. `create_sta_mode` makes a mode with SDC's default units.
- StaMode and StaScenario have `has_current_access` (layout_engine #464):
  `current_sta_mode` scopes the constraint gets without `-of` (none when no mode is
  current, as LE's own classes do) and short tokens (`sta_clock:CLK`);
  `current_sta_scenario` is the scenario computed properties read (STA-090).
  `get_sta_modes`/`get_sta_scenarios` list every one. STA never sets either itself.

### 5.6 Parasitics (STA-041…043)

#### 5.6.1 Parasitics in the database (LE-9, STA-041)

RC networks are database objects of two **core** LE classes (LE-9), so the extraction
extension and STA never call each other: the extractor (or LE's SPEF reader, or STA's
estimator) writes them, and STA's mutation listener sees which nets changed. Other
consumers (IR drop, EM, a GUI view of RC) can read them too.

| Class | Parent | Fields |
|---|---|---|
| `RcCorner` | root | `name`, `temperature`, `resistance_scale`, `capacitance_scale`, `coupling_scale` |
| `NetParasitics` | `RcCorner` | `net` (occurrence reference, LE-4); `source` (extractor or estimator name, `spef:<file>`); `node_count`; `node_pins` and `node_pin_index` (occurrence pin/port references and the node each sits on); optional `node_x`, `node_y` (dbu arrays) and `node_names`; `res_a`, `res_b` (u32 arrays), `res_ohms` (float array); `cap_node`, `cap_farads`; `cc_node`, `cc_other` (NetParasitics references), `cc_other_node`, `cc_farads`; optional reduced π (`c1`, `r`, `c2`) for SPEF `*R_NET` |

- Arrays are LE-7 shared numeric arrays, so a million nets cost a million objects, not
  tens of millions.
- Contract (LE's `docs/PARASITICS.md`, shipped with LE-9): every pin of the net is a
  node; resistors join nodes of the same net; values are SI. A coupling cap may be given
  on one side or both; readers mirror it and de-duplicate pairs by (net, node, other net,
  other node). A lumped net is one node per pin, caps and no resistors.
- The extractor creates, replaces (update) or deletes `NetParasitics` objects in batches.
  Each change dirties that net for STA (§5.12).
- LE-9 shipped before STA-041, so STA never had interim classes. LE also provides the
  producer helper (`<le/parasitics.hpp>`'s `le::ext::ParasiticsBuilder`) and the shape
  check (`le::edit::check_net_parasitics`), so STA has no `include/sta/parasitics.hpp`;
  its tests' mock extractor uses LE's builder.

#### 5.6.2 Store and reduction

- The engine's `ParasiticCache` (`src/parasitics/cache.hpp`, `engine->parasitics(view)`)
  maps each flat net and RC corner to an immutable `NetRc` holding its `NetParasitics`
  arrays (LE-7), so nothing is copied. Scale factors per corner (R, C, CC) are applied
  when read. A net's object is found through `FlatNetlist::net(occurrence)`; one naming
  a net the linked design doesn't have, or failing LE's shape check, is skipped with a
  warning (STA-PAR-003, STA-PAR-001). Two objects for one net and corner: the newest
  read wins. The listener's NetParasitics changes are applied per object (a bulk batch
  or an RcCorner change reads everything again); a net is dirty only when its network
  really changed (same object, same arrays by identity, same couplings, same scales),
  and `changed_since()` gives each scenario's delays the nets it has not seen (§5.12). A NetRc
  taken earlier stays valid.
- **Moments.** For an RC tree, path-resistance recursions from the driver: downstream
  capacitance, then `μ1(k) = Σᵢ R(k,i)·Cᵢ` (Elmore), `μ2(k) = Σᵢ R(k,i)·Cᵢ·μ1(i)` and
  `μ3(k) = Σᵢ R(k,i)·Cᵢ·μ2(i)`, each in O(N) with two traversals. For a non-tree network (resistor loops), solve
  `G·μq = C·μ(q−1)` with the driver node fixed, by preconditioned conjugate gradient
  (G is SPD once the driver is grounded); dense LU below 64 nodes.
- **Driving-point π model** (O'Brien–Savarino) from the first three admittance moments:
  `C_near`, `R_π`, `C_far`. Cached per (net, corner, driver, coupling factor) in the
  NetRc, so it lasts until the net's network changes. 0-ohm resistors short their
  nodes first; parallel resistors make a mesh. A net with no resistors is lumped (all
  at the driver); nodes with no resistive path to the driver are counted and get no
  moments. A network that is only a reduced π model (SPEF `*R_NET`) is used as it is,
  and its `C1 + C2` is the wire's capacitance.
- **Coupling caps** when SI is off: grounded, multiplied by `coupling_cap_factor`
  (default 1.0). When SI is on, grounded for the π model and kept for §5.10.

#### 5.6.3 SPEF (LE-14; STA-042)

SPEF is the file form of LE's core `RcCorner`/`NetParasitics`, and other tools need it
too, so its reader and writer are Layout Engine's (`read_spef`/`write_spef`, LE-14,
layout_engine #490), not STA's. STA's first implementation (sta PR #124) is held as
LE-14's reference and closed when LE has it; STA-042 then checks that STA times what
`read_spef` made. What LE-14 is asked for:

- IEEE 1481 SPEF: header (`*SPEF`, `*DESIGN`, units `*T_UNIT *C_UNIT *R_UNIT *L_UNIT`,
  `*DIVIDER`, `*DELIMITER`, `*BUS_DELIMITER`), `*NAME_MAP`, `*PORTS`, `*D_NET` with
  `*CONN` (`*P`/`*I`, direction, `*C` coordinates), `*CAP` (ground and coupling),
  `*RES`, `*INDUC` (ignored, with a warning count); `*R_NET` (reduced π models, used as
  is); `*END`.
- `read_spef ?-rc_corner c? ?-scale_res f? ?-scale_cap f? ?-scale_coupling f?
  ?-path instance_path? file`. Parse in parallel by splitting at `*D_NET` boundaries
  after the name map, into build lists; then create the `RcCorner` if needed and the
  `NetParasitics` objects in one batch (an import, not undoable, like LE's own file
  readers), replacing any a net already had in that corner. Unknown nets and pins are
  reported with a count.
- `write_spef ?-rc_corner c? file` writes the corner's `NetParasitics` objects
  (used for round trips and by SPICE correlation).

#### 5.6.4 Nets without RC

STA estimates no RC. A net with a `NetParasitics` object at the scenario corner's RC
corner (from an extractor, SPEF, or the separate RC estimation extension of §3.6) is
timed with it; any other net is timed with its pin loads and `set_load` values only,
with no wire. The net's computed property `.sta_rc_source` says which (for the current
scenario, else the first active one; late analysis): `parasitics:<source>` or `none`.
Delay calculation (STA-050) implements it, and reports once per update how many nets
had no RC. The property is STA-073's, from `Engine::rc_source`.

**No wire-load models.** Liberty wire-load models are fanout-based guesses that stopped
tracking real wires around 0.18 µm, and production flows no longer use them, so STA
doesn't evaluate them. The liberty extension still reads `wire_load` groups (they're
part of the format), and the SDC commands (`set_wire_load_model`, `_mode`,
`_min_block_size`, `_selection_group`, STA-035) are still accepted and recorded, so
existing SDC files read and `sta_write_sdc` writes them back; timing ignores them, and
STA-050 reports that once per mode that has any (an info message). (STA-043, wire-load
models, was dropped.)

### 5.7 Delay calculation (STA-050…053)

#### 5.7.1 Per-edge contract

For each delay edge e (from vertex u to v) and active scenario s, compute, per
(input rf → output rf) arc and per min/max: delay, output slew (canonical), and the
data reports need (Ceff, table points used, iterations). Inputs: u's slew
(canonical, per rf and min/max), and the load model of the net driven at v (for cell
arcs) or the RC path to v (for net arcs).

Cell-arc delay calc for a driver vertex is done once per (driver, scenario) for all of
its arcs with the same load. The resulting driver waveform feeds every net arc of that
net, so wire delays to every load come from one reduction.

#### 5.7.2 NLDM tables and thresholds (STA-050)

- Lookup: find the bracketing index on each axis, clamping the segment to the first or
  last for **linear extrapolation** outside the table (count extrapolations per arc for
  `sta_explain_delay`; warn above `table_extrapolation_warn`, default 25 % of
  the axis span). Bilinear (2-D) and trilinear (3-D); a 1-entry axis is constant.
  `f = (1−t)(1−u)f₀₀ + t(1−u)f₁₀ + (1−t)u f₀₁ + t·u f₁₁`, `t = (x−x₀)/(x₁−x₀)`,
  `u = (y−y₀)/(y₁−y₀)`.
- **Canonical slew.** A library's table transition `T` measured between thresholds
  `l`, `h` (fractions) with derate `d` means the time between thresholds is `T·d`, and
  the equivalent full ramp is `S = T·d/(h−l)`. Convert canonical → table units at each
  lookup: `T = S·(h−l)/d`.
- **Delay thresholds.** A cell delay is measured from the input crossing at the input
  threshold to the output crossing at the output threshold, both of the arc's library.
  When a net connects pins whose libraries use different thresholds, the net arc adds the
  shift `(p_recv − p_drv)·S_load` (rising; mirrored for falling) so the arrival at the
  receiver is at the receiver's threshold.
- **Loads.** A driver sees its net's wire capacitance and every other pin and port on
  it. Pin caps are `rise_`/`fall_capacitance` per output transition, from the corner's
  early or late binding (`_range` isn't read by the liberty extension yet). The wire is
  the net's `NetParasitics` total at the RC corner (couplings grounded ×
  `coupling_cap_factor`). A `set_load` on a net replaces it (with
  `-subtract_pin_load`, minus the pins). A `set_load` on a port is that port's pin
  capacitance, or wire with `-wire_load`. `set_port_fanout_number` and
  `set_fanout_load` count only towards DRV fanout (§5.7.7), not capacitance.
- **Lumped load (no R):** `delay = table(S_in, C_total)`, `slew = table(S_in, C_total)`.
- **Input ports.** `set_driving_cell` runs the driving cell's arc (`-lib_cell`,
  `-library`, `-pin`, `-from_pin`, `-input_transition_rise/fall` (default 0), with
  `-rise/-fall`, `-min/-max`, `-clock`/`-clock_fall` restricting it), with the port's
  actual load and RC, and adds its delay to the port's arrival. `-dont_scale` uses the
  driving cell's library values without voltage or k-factor scaling; `-no_design_rule`
  skips the driving cell's pin limits on the port. These are SDC 2.2's options; the
  `-multiply_by` some tools add isn't supported.
  `set_drive R`, always with the net's total capacitance: `delay = R·C_load` and canonical slew `R·C_load·ln((1−l)/(1−h))/(h−l)`
  (an RC charge measured between the transition measure's thresholds `l`, `h`).
  `set_input_transition` sets the slew with no delay. The three override each other
  per case (rise/fall, min/max): the latest wins. **Transitions the user gives or STA
  reports are measured 10–90 %** by default, as commercial tools do: the
  `transition_lower_pct`/`transition_upper_pct` options (10, 90) set the measure, with no
  derate, for `set_input_transition`, `set_ideal_transition`, `set_clock_transition`, a
  driving cell's `-input_transition_*`, `set_drive`'s slew, `set_max_transition` (STA-068)
  and every reported transition (STA-07x). Libraries' tables keep their own thresholds
  and `slew_derate_from_library`. Ports' delay thresholds are 50 %. A clocked
  driving cell or input transition (`-clock`) is kept for search (STA-061) to apply to
  that clock's arrivals. `-dont_scale` has no effect until library scaling exists, and
  `-no_design_rule` matters for DRV (STA-068). SDC doesn't define these (RES-01): they
  are STA's choices, documented in `COMMANDS.md`.
- **Ideal nets and clocks**: zero wire delay. The slew comes from `set_ideal_transition`
  or `set_clock_transition`, else 0. STA-050 does ideal nets (`set_ideal_network`, through
  combinational cells unless `-no_propagate`; a net's ideal transition is the one set on
  any of its pins); ideal clock networks' slews come from clock propagation (STA-060), and
  `set_disable_timing` and case analysis with STA-061.
- **Parallel.** Level by level: each vertex's incoming edges and its slew are one task,
  so the result is the same for any thread count. Latch D→Q edges are timed after every
  slew is known and add nothing to Q's slew. A scenario's result is kept until the
  database changes (`Engine::delay_calc`), then updated (§5.12.2).
- **Three-state.** `three_state_enable` arcs use the cell_rise/fall tables.
  `three_state_disable` arcs are timed (the `ignore_tristate_enables` option turns
  them off).

#### 5.7.3 Effective capacitance and driver model (STA-051)

A ramp-driver charge-matching Ceff, in the family of Qian–Pullela–Pillage and
Dartu–Menezes–Pileggi:

1. Reduce the net at the driver to a π model (`C1`, `R`, `C2`), with each pin's
   capacitance (and a port's `set_load`) at its node; `C_tot` includes pin caps. This is
   done once per driver, transition and early/late analysis; equal cases share it.
   - A net without resistance, an ideal net, and a net with `set_load` on it are lumped.
   - A net with only a reduced π model has its other pins at the far end.
   - **RC that doesn't connect a driver to every pin of the net, or has no node for one,
     is an error** (STA-DLY-006): there is no right delay for it, and a guess would look
     like one. Capacitance cut off from the driver that has no pin is left out of the π
     model.
2. Start with `Ceff = C_tot`.
3. Look up `S = slew(S_in, Ceff)` (canonical, i.e. a ramp from 0 to 1 in time `S`).
4. Charge matching up to the threshold fraction `x` at `t_x = x·S`, with `τ = R·C2`:
   `Ceff_x = C1 + C2·[1 − (τ/t_x)(1 − e^(−t_x/τ))]`.
5. Use `x` = the output delay threshold for the delay Ceff, and the end of the slew
   measurement for the slew Ceff, as fractions of the transition done: a falling output
   is at 1 − threshold, so its slew ends at 1 − `l`. Iterate steps 3–4 for each until
   `|ΔCeff|/Ceff < 1e−3` (at most 10 iterations; on failure, use the last value and count
   `STA-DLY-007`). After the first pass take secant steps: when the wire's resistance is
   near the driver's, putting step 4's value straight back crawls (6 % of 20,000 random
   cases didn't settle in 10 passes, the worst 3.6 times too large; with secant steps all
   settled, within 0.002 %).
6. Delay = `delay(S_in, Ceff_delay)`; driver slew = `slew(S_in, Ceff_slew)`.
7. **Thevenin resistance** for wire waveforms and SI:
   `R_d = ΔS_meas / (ΔC·ln((1−l)/(1−h)))` from two table lookups around `Ceff`
   (`ΔS_meas` is the change in measured slew between thresholds `l`,`h`).

`sta_explain_delay -from -to` prints every step: the π model, iterations,
table lookups with their axes, extrapolation flags, and the resulting delay and slew.

#### 5.7.4 Wire delay and slew

The driver waveform is a saturated ramp with canonical slew `S_d`, crossing the delay
threshold at the cell delay. For each load node k:

- Two poles and a zero, the Padé approximant of the first three moments:
  `H(s) ≈ (1 + b·s)/(1 + a1·s + a2·s²)`, `a1 = (μ1μ2 − μ3)/(μ1² − μ2)`,
  `a2 = a1·μ1 − μ2`, `b = a1 − μ1`. A fit is valid when its poles are real and stable
  and its step response never passes 1 (the slower pole's residue isn't negative). It
  may dip below 0 first (`b < 0`, the far end of a line): every threshold is still
  crossed once. If it isn't, use two poles alone
  (`a1 = μ1`, `a2 = μ1² − μ2`, `b = 0`). The ramp response is analytic, and the
  threshold crossings are solved by safeguarded Newton. If neither fit is valid, use one
  pole with `τ = μ1(k)`:
  - `v(t) = (t − τ(1 − e^(−t/τ)))/S_d` for `0 ≤ t ≤ S_d`;
  - `v(t) = 1 − (τ/S_d)(e^(S_d/τ) − 1)·e^(−t/τ)` after.
- Why the third moment: a load near the driver on a net with more wire beyond it has
  `μ2 > μ1²`, which two poles without a zero can't match. Against an exact transient of
  1440 loads on 400 random RC trees, delays within 2 % were 77 % with one pole, 89 %
  with two (worst error 126 %), and 98 % with the zero (worst 7.9 %). Load slews: 92 %
  within 2 % with two poles (worst 44 %), 98 % with the zero (worst 16 %).
- Wire delay = the load's threshold crossing − the driver's threshold crossing. Load slew
  = the time between the load library's slew thresholds on the response, converted to
  canonical.
- `wire_delay_model elmore` (one pole only) is an option for speed and comparison. D2M
  (`ln2·μ1²/√μ2`) isn't implemented: nothing in STA estimates delays.
- Multiple-driver nets (three-state buses): each driver is computed separately with the
  other drivers' output caps as load.

#### 5.7.5 CCS (STA-052)

`delay_calc_model auto` (the default) or `ccs`; `nldm` turns it off. For arcs with CCS data:

1. The driver is the CCS current source: interpolate the current waveform `I(t)` in
   (input slew, load) from the four surrounding `vector`s, as the Liberty CCS
   specification describes (reference-time-aligned, normalized to charge).
2. Ceff by charge matching against the π model (as §5.7.3, using the CCS-derived
   voltage waveform `V(t) = ∫I dt / Ceff`, iterated).
3. The output waveform is the integrated voltage at `Ceff`. Delay and slew are read from
   it; wire responses use the same §5.7.4 transfer function applied to the sampled
   waveform (convolution with the one- or two-pole impulse response).
4. Receiver pins use CCS receiver caps: `C1` until the input reaches the delay
   threshold, `C2` after, both looked up at the arriving slew. Their effect on the
   driver is a second Ceff pass.

As built:

- Each current waveform is kept as the times by which it has given 14 fixed fractions of its
  charge, from its reference time. On one capacitance those are the times its voltage passes the
  fractions, so bilinear interpolation of them is that of a delay table.
- Behind a wire the voltage is followed from one fraction to the next, instead of at one
  effective capacitance: the current is that of the library's output which is at the same voltage at
  the same time (found by its load, between the near capacitance and the total), and the
  far capacitance follows as one pole. Against a resistor driving a pi load, whose answer is
  known, one capacitance for each half of the transition was 4 % (delay) and 6 % (transition) off
  on average, and this 0.2 to 0.5 % and 0.7 to 1.3 %.
- Receivers: `C1` until the *driver's* output passes its delay threshold, `C2` after, at the
  arriving slew estimated from the wire's moments. What they have more than their pins' capacitances is
  added to the pi model's admittance to first order, so the net isn't reduced again.
- The option is the session's, not a scenario's, as all options are.
- Waveforms are kept for the drivers of nets with RC only.

Arcs without CCS data fall back to NLDM, counted in STA-DLY-010 and listed by
`sta_audit -only cell_without_currents`. Full waveform propagation (non-ramp waveforms carried
between stages) isn't done; what that costs is in §9.6.

#### 5.7.6 Clock network delays

Same engine; clock nets with `set_ideal_network` or ideal clocks skip it. Propagated
clocks (`set_propagated_clock`) use computed delays.

#### 5.7.7 DRV quantities

Each vertex's slew, each driver's load and each net's fanout, for the limits (§5.8.9), come from
the delay calculation when they are asked for: nothing more is saved.

#### 5.7.8 Overridden delays, transitions and checks (STA-053)

- Overrides are `StaDelayOverride`, `StaTransitionOverride` and
  `StaCheckOverride` objects under a scenario (simple inputs), made with the generated
  `create_sta_delay_override -scenario s -kind CELL|NET -from pin -to pin ?-rf RISE|FALL|BOTH?
  ?-min_max MIN|MAX|BOTH? ?-add true? -value v` (`-from_port` and `-to_port` for a net at a
  top port), and `create_sta_transition_override`,
  `create_sta_check_override -check SETUP|HOLD|RECOVERY|REMOVAL|NOCHANGE_SETUP|NOCHANGE_HOLD`. STA's
  create check resolves the arc in the database, without the linked netlist, and refuses one that
  doesn't exist. `delete_sta_delay_override [get_sta_delay_overrides -of $s]` removes them.
- Per case, the last absolute override replaces the calculated value, and every incremental one is
  added after derates, whatever the order. An absolute delay or check is derated as the calculated one
  is. Crosstalk comes on top. A transition is absolute only.
- `delaycalc::Overrides` holds a scenario's, resolved to edges, checks and vertices of the graph
  each time the delays are brought up to date; absolute delays are in `DelayCalc::edge()`, increments
  in `DelayCalc::added()`, which `Derates::delay()` adds, and checks are applied where
  `Slacks` works them out. `DelayCalc::update` compares them with the last result's.
- Reports have "override" at those points.

### 5.8 Search: clocks, arrivals, checks (STA-060…068)

#### 5.8.1 Tags

- A **Tag** is an interned tuple `{clock edge (clock, rf) or none, rf at this vertex,
  is_clock_path, is_genclk_source_path, exception state id}`, per mode.
- Each vertex holds, per scenario and min/max, a small array of `(TagId, arrival, …)`
  (float, or statistical moments, §5.9.3). Arrivals with equal tags merge by max (late) or
  min (early).
- No predecessor pointers are stored: path tracing recomputes them (fanin u where
  `arrival(u) + delay(e) == arrival(v)` within an ε). This saves memory.
- **Slews are not per tag**: per (vertex, rf, min/max), worst-merged (largest late,
  smallest early), as common GBA tools do. PBA recomputes path slews (§5.9.5).

#### 5.8.2 Clock propagation (STA-060)

- Sources: `create_clock` pins and ports (a virtual clock has none). Clock arrival =
  edge time + source latency (early/late, rf) + network part: for an ideal clock,
  `set_clock_latency` network latency is added at register clock pins; for a propagated
  one, computed delays.
- Propagation goes through combinational cells by unateness (`set_sense` overrides;
  `-stop_propagation`). It stops at register clock pins and other sequential pins, and at
  data pins of non-clock cells unless the clock is used as data (then a data tag
  continues).
- **Generated clocks:** waveform from the master (`-divide_by`, `-multiply_by`,
  `-duty_cycle`, `-invert`, `-edges`, `-edge_shift`); `-master_clock` with `-add`;
  `-combinational`. Source latency = the master clock's arrival at the generated
  clock's `-source` pin (traced through the master's network), plus the path from the
  source pin to the generated clock's own definition point (register CK→Q for dividers,
  combinational otherwise). Generated clocks are ordered by dependency (a generated
  clock's master can itself be generated); a cycle is an error.
- Clock gating (non-ICG): a clock passing an AND/OR-type gate (by Liberty function)
  whose other input is data produces a clock-gating check (§5.8.6).
- `set_clock_transition` overrides slews at register clock pins for ideal clocks.

How STA-060 builds it (`src/search/`; what users see is in `COMMANDS.md`, "Where clocks go"):
- **Two passes.** `search::ClockNetwork` is per mode and needs no delays: resolved clocks
  (waveforms, masters, latency and transition settings) and each clock's points: the
  vertices it reaches, which (clock edge, transition) pairs get there, whether delays are
  computed there, whether it is a clock pin, and whether it is still a clock or used as
  data. It comes first because delay calculation takes the ideal networks' slews from it
  (`delaycalc::Inputs::clock_slews`). `search::ClockArrivals` then adds a scenario's
  delays. `Engine::clock_network(view, mode)` and `clock_arrivals(view, scenario)` cache them.
  After an edit to the connections `ClockNetwork::build()` takes the last network's points
  when no clock gets to what the edit changed (`followed()`): the constraint objects are the
  same and name the same pins, the arcs pass the same, no point has other edges out or
  another level. Only the ways to generated clocks are traced again, since they go through
  registers.
- Arrivals are kept relative to the clock's own edge, per (early/late, clock edge,
  transition), so a multiplied or multi-pulse waveform needs no more storage. No predecessors
  are kept here (§5.8.8 has them).
- Every clock is traced first, since where a clock goes doesn't depend on its waveform; then
  masters are found, ranked, and waveforms derived rank by rank. Each clock has one
  master, so a cycle is a chain that comes back to itself.
- Source latency paths: a clock slower than its master is traced through registers,
  any other through combinational cells, each falling back on the other. This keeps a bypass
  mux or a select register out of the latency.
- An ideal master gives a generated clock its source latency plus its network latency where
  it enters the divider, and no cell delays; the generated clock's own latencies are added to
  that (0.5 on every clock gives 0.5 on the master's registers and 1.0 on a divided
  clock's). SDC doesn't settle this: it is STA's choice.
- Several possible masters without `-master_clock` are an error: from the command when they are
  defined on the `-source` pin, else from propagation (a later command can change which clocks get
  there). A generated clock on the source of one with another master needs `-add`.
- `gates()` lists combinational cells where a clock meets data, AND-type or OR-type
  by the clock level at which the enable changes the output, over the values of the other
  inputs that let the clock through (constants held). So `A & !B` is AND-type for both.
- `-divide_by` N for odd N falls N/2 periods after it rises (it was rounded down).
- `all_registers -clock/-rise_clock/-fall_clock` builds a
  network from the constraints as they stand, on the engine's timing graph.
- Case analysis and disabled arcs come first (§5.8.3's `ModeArcs`). `-dynamic` latency only
  matters to CRPR (§5.8.8).

#### 5.8.3 Arrivals (STA-061)

- **Startpoints:** input ports with input delays (arrival = clock edge
  (`-clock_fall`) + value + the clock's source latency, + ideal network latency unless
  `-network_latency_included`; `-source_latency_included` skips the source latency;
  `-reference_pin` uses that pin's clock arrival instead), register clock→output arcs
  (launch at the clock arrival at CK), latch D→Q (§5.8.5), and unclocked inputs
  (none-clock tag, timed only if `time_unconstrained_data` is on).
- **Propagation** is per level, in parallel: for each vertex v in level L and each
  active scenario, compute delays of v's fanin edges (§5.7) then arrivals
  `arr(v,tag′) = max/min over fanins (arr(u,tag) + delay(e))`, with `tag′` the tag
  transition along e (rf by the arc's sense; exception state advanced at `-through`
  pins).
- **Case analysis:** constants from `set_case_analysis` and `set_logic_*`, and tie cells
  (Liberty constant functions), propagate forward through Liberty functions (3-valued).
  An arc whose `when` is false under the constants, or whose input is constant, is
  disabled. Constant pins carry no arrivals.
- `set_disable_timing` (cell, lib cell, pin, `-from/-to`) disables edges per mode.

How STA-061 builds it (`src/search/`; what users see is in `COMMANDS.md`, "Where data goes"
and "Constants and disabled arcs"):
- **`search::ModeArcs`** is per mode and comes before clocks and delays: each pin's
  constant and transitions, and which (in, out) transition pairs each edge passes, in one
  byte. An arc is judged by its cell's function under the constants (does the output still
  follow the input, and in which sense), which covers muxes and XORs without
  `when` conditions. Clocks, clock gates and slews all follow it.
  `Engine::mode_graph(view, mode)` gives it with the graph to walk: the design's, or a copy levelized again when
  the mode's own disabled edges break a loop. A constraint edit that changes no arc keeps both.
- **`search::Arrivals`** is per scenario, on top of `ClockArrivals`, and relative to the
  launching clock's edge like it. A tag for now is (clock, its edge, whether it is the
  clock itself as data): the transition is an index of the stored value, clocks' own
  arrivals stay in `ClockArrivals`, and exception states come with STA-063.
- Levels run one after the other. Each chunk of a level gathers its own list and they are
  joined in chunk order, so storage and results don't depend on the thread count.
- Delays are computed before arrivals, in their own pass (§5.7), not vertex by vertex with them.
- Preset and clear arcs aren't timed, nor counted in slews, unless
  `async_pin_to_output_paths` is on: then `ModeArcs` lets them pass, so arrivals,
  slews, slack, paths and loops all have them. Clocks never go through.
- An input delay that can't be placed in time (no such clock, a reference pin its clock
  doesn't reach) is an error, not a delay from 0. `-reference_pin` doesn't add latencies.
- `set_ideal_latency` counts for data arrivals at its pin on ideal nets. SDC doesn't say
  more: STA's choice.
- Latch D→Q: §5.8.6.

#### 5.8.4 Checks, relations and required times (STA-062)

- **Endpoints:** register data pins with Liberty setup/hold (and recovery/removal on
  async pins), output ports with output delays, `set_max_delay`/`set_min_delay -to`
  points, data checks, clock-gating checks, and (when enabled) unconstrained endpoints.
- **Clock edge relationship** for a check with launch clock L and capture clock C:
  expand both waveforms over their common base period (LCM of the periods, capped at
  `clock_lcm_limit` edges, default 1000; above it, warn and use the nearest-edge rule
  without expansion).
  - **Setup:** for each launch edge `tL`, the capture edge `S(tL) = min{tC > tL}`;
    `setup_rel = min over tL of (S(tL) − tL)`.
  - **Hold** (two checks, take the stricter): `H1 = max{tC ≤ tL} − tL` (the capture
    edge before the setup edge must not catch the new data), and `H2 = S(tL) − tL⁺`
    with `tL⁺` the next launch edge, where `tL⁺ ≥ S(tL)` (the next launch must not corrupt
    the setup capture; a launch before that edge, from a faster clock, is the one it
    catches). `hold_rel = max over tL of max(H1, H2)`. For one clock and one edge type this gives
    `setup = T`, `hold = 0`.
  - **Multicycle:** `-setup N` (default `-end`) moves the capture edge N−1 capture
    periods later (`-start` moves the launch edge earlier by launch periods). `-hold M`
    (default `-start`) moves the hold edge relative to the default hold edge, which
    itself follows the setup edge: same clock gives `hold_rel = (N−1−M)·T`. A test
    matrix in STA-062 pins down the cross-clock cases.
- **Required (setup):** `capture clock arrival at the check pin (early; it already
  includes the capture edge time and latency) − library setup (table at clock and data
  slews) − setup uncertainty`. Hold mirrors it: late capture clock arrival + hold +
  hold uncertainty, and the data arrival must be ≥ it. Output delays:
  `required = edge + clock latency − output_delay_max` (setup) and
  `edge + latency − output_delay_min` (hold, where arrival must be ≥ required).
- **Max/min delay** exceptions replace the clock relation by the value
  (`-ignore_clock_latency` drops the clock arrivals).
- **Uncertainty:** `set_clock_uncertainty` on the capture clock or pin (setup/hold),
  inter-clock (`-from/-to`) wins over per-clock.
- **Required propagation** (reverse levels, per tag): `req(u,tag) = min over fanout e
  (req(v,tag′) − delay(e))` (max for early). Slack(v) = the worst over tags of
  `req − arr` (setup) or `arr − req` (hold).
- **Path groups:** one per capture clock; `auto_async`,
  `auto_clock_gating`, `auto_default` (unclocked); `group_path` groups (with
  `-weight`, recorded).

How STA-062 builds it (`src/search/`; what users see is in `COMMANDS.md`, "How slack is
worked out"):
- **`relations.hpp`** has the edge arithmetic as pure functions, multicycles included, so
  STA-063 only passes them in. The common period comes from the ratio of the periods, not
  from an LCM of rounded numbers.
- **`search::Slacks`** is per scenario, on top of `Arrivals`, and in the same frame: required times are
  relative to the launching edge, one per kept arrival (tag, early/late, transition).
  `for_each_check(vertex)` works out an endpoint's checks again with every number a report
  shows, for STA-067 and STA-070; only required times and each endpoint's worst slack per
  group are kept.
- **Jitter** doesn't count for the hold check of an edge against itself.
- Liberty checks with a clock pin, output delays, and the data, clock gating and no-change checks of §5.8.7.

#### 5.8.5 Exceptions engine (STA-063)

- `-from` matches at startpoints (pins, or the launch clock via the tag's clock); the
  match is recorded as the tag's exception state. `-through` lists advance the state when
  the arrival passes a listed pin (with rf). `-to` and the capture clock are checked at
  endpoints.
- At an endpoint, the active exceptions are those whose state is complete and whose
  `-to` matches; priority as §5.4.6. A false path drops the path; multicycle adjusts the
  relation; max/min delay replaces it.
- Only exceptions with `-from` pins or `-through` create states, to limit tags. A test
  matrix covers every exception type × point kind × rf qualifier × priority pair.

How STA-063 builds it (`src/search/exceptions.{hpp,cpp}`; what users see is in `COMMANDS.md`,
"Timing exceptions and path groups"):
- **States:** a tag has a state number, and `Arrivals` the table of states: which
  exceptions its paths matched the `-from` of and how many `-through` sets they met. Numbers are
  given out per level in vertex order, so they don't depend on the thread count. Exceptions
  with only clocks and a `-to` have no state: `effect()` looks them up at the endpoint. False
  paths that no longer differ share a state, and paths false wherever they end are dropped on
  their way.
- **Relations:** a multicycle moves the relation found once per pair of clock edges
  (`relations.hpp`, `moved()`). Hold follows the setup multicycle that wins; `-hold` is
  chosen on its own. Without `-setup`/`-hold`: setup N, hold 0.
- **Max/min delays** replace the relation only. `-ignore_clock_latency` needs launch
  arrivals without latency, so arrivals that may meet one are kept twice (`Tag::no_latency`).
  With a delay in the mode, inputs without an input delay start at 0 and checks or output ports without a clock
  are endpoints with clock -1, in `auto_default`, for the paths a delay matches.
- **`set_clock_groups`** wins over every exception, a delay included.
- **`group_path`** takes a path out of `auto_async` and `auto_clock_gating` too. STA's three
  names (`model/path_groups.hpp`) are refused for clocks and groups, when they are made and
  again at timing, for older files: groups are found by name.
- **Hierarchy:** a hierarchical pin in `-through` stands for the loads on its other side; a hierarchical cell in
  `-from`/`-to` for the leaf cells in it.
- **`-from` a register's or latch's output** (provisional) means the
  paths launched through it, from the clock pin on (`Exceptions::outputs_`, `launch()`). For a max delay that is
  never looser than starting at the output, which would leave out the launch latency and the register's delay;
  for a min delay it would be, so that is an error.
- **Left out, as errors:** cutting paths at a `-from`/`-to` pin in their middle (max/min delay), and
  `-probe`. For the other kinds such a pin is ignored with a warning.
- **Open choices:** a multicycle without `-setup`/`-hold`, uncertainty with max/min
  delays, inputs without an input delay, and `group_path` against the two default groups.

#### 5.8.6 Latches and time borrowing (STA-064)

What users see is in `COMMANDS.md`, "Latches". SDC leaves three things open; decided:
data belongs to the first opening strictly after its launch (the only reading that suits
pulsed latches, and the one for flip-flops); a path stops at a latch and the next starts there;
slack at a latch is the time left until the latest the data may come.

How STA-064 builds it:
- **Edges** (`relations.hpp`, `relate_latch()`): the opening after the launch, the closing after
  that for setup, and the closing before for hold. `opening_edge()` (`latches.hpp`) finds the clock's edge that
  opens a latch, also behind a pulse generator, where one edge makes both.
- **Borrowed starts** are ways to arrive (`Fanin::Kind::borrow`) at the latch's output, beside
  the enable's launch and with the same tag: clock, opening edge and the exceptions' state from the enable pin. So
  no tag is added, and the path search and exceptions need nothing new. Of the data there only the worst
  counts, per data transition. `reference` is the enable's early arrival, `external` the time borrowed.
- **Order.** Arrivals are first worked out without borrowing, with a place for each tag that
  borrowing may bring. Then what changes is worked out again in one order that goes through latches too
  (depth first from the latches' outputs), so latches in a row need one pass. Only loops need more. Times only get later
  and a latch's closing bounds them; after `latch_max_iterations` passes the outputs in loops that still change take that
  bound (`latch_unsettled_`), so it always ends, and never too early.
- **Late data:** the next path starts at most when the latch closes, the clock late. Setup and
  `set_max_time_borrow` don't count there, so arrivals don't depend on them.
- **CRPR:** no credit for a path that starts with borrowed time (its launching clock is some earlier
  path's). A borrowing limit isn't moved by the credit (`Check::most_credit`).
- **Held open** by a constant: the mode's graph has D→Q as an ordinary arc (`TimingGraph::hold_open()`).

#### 5.8.7 Other checks (STA-065)

- **Clock gating:** inferred gates (§5.8.2) and `set_clock_gating_check -setup -hold
  -high|-low` (default by gate function: AND → active-high), plus ICG Liberty arcs. Done: a
  gate's checks are captures in `Slacks` like a register's, without a library check. Hold is
  against the edge that closes the gate: the opening edge's relation, later by the clock's longest pulse of that kind.
- **Data checks:** `set_data_check -from -to -setup|-hold ?-clock?` (the related pin
  acts as the clock). Done, with Liberty's non-sequential checks: one more capture in `Slacks`, whose
  clock edge is that of the data at the related pin (`Slacks::each_reference()`). Setup is between data of the
  same edge, hold one period before. No CRPR credit: the related data's own way to its clock isn't known there.
- **Min pulse width:** Liberty `min_pulse_width_high/low` or `min_pulse_width` arcs,
  and `set_min_pulse_width`. The pulse at a clock pin is the late opening arrival vs the
  early closing arrival, with CRPR. Done with the period, in `search/pulses.hpp` and
  `sta_clock_pulses`: each pin's worst clock against the longest minimum, less duty-cycle jitter but
  not uncertainty. The credit is the smaller of the two edges' spreads at the pin, whatever
  `shared_clock_credit_edges` is, since they are never the same transition.
- **Min period:** Liberty `min_period` and `minimum_period` arcs, against the clock's period less
  its cycle jitter. **No-change** checks from Liberty are captures in
  `Slacks`, each for one transition of the data; the hold one has the relation of a clock gate's. **Skew** checks from
  Liberty are a kind of `sta_clock_pulses`: a maximum, between pins with the same clock.
  **Recovery/removal** on async pins, as setup/hold.

#### 5.8.8 CRPR (STA-066)

- **Common point.** Clock-network vertices keep, per (clock, rf, min/max), the fanin
  that gave their arrival (a clock-only predecessor array: clock networks are small).
  For a check, walk the launch path (late for setup) and capture path (early for setup)
  up from the two clock pins using levels, to the last common vertex `cp`.
- **Credit** = `arr_late(cp) − arr_early(cp)` at the rf both paths have there
  (`shared_clock_credit_edges same`, the default). With `shared_clock_credit_edges either`, the smaller credit of
  the two rfs is used when they differ.
  - SI deltas on the clock network are excluded from the credit when launch and capture
    edges differ (cycle-to-cycle effects need not repeat), and included for same-edge
    (hold) checks. That is the net delays' deltas; what the changed slews do to the cells behind them stays in.
  - Statistical credit with POCV: §5.9.3.
- **GBA endpoint slack with CRPR, exactly** (credit ≥ 0, so it only helps):
  1. Compute GBA slacks without CRPR.
  2. For endpoints with slack < `shared_clock_credit_below` (default 0, i.e. violators; or
     on demand for a report), enumerate their paths in GBA order (§5.8.10) and compute
     `slack + credit` per path.
  3. Stop when the next path's GBA slack ≥ the best post-CRPR slack found.

  The result is the exact CRPR slack with bounded enumeration, in the spirit of the
  path-based CPPR methods from the TAU 2014 contest (UI-Timer, OpenTimer; §12). WNS and
  TNS use refined values.

How STA-066 builds it (`src/search/crpr.hpp`; what users see is in `COMMANDS.md`, "Clock
reconvergence pessimism"):
- `search::Crpr` keeps each clock point's worst predecessor, early and late, and each generated
  clock's way from its master. `credit(late way, early way)` compares two whole ways. It is null, and
  costs nothing, when no clock is anywhere later than it is early.
- Step 2 and 3 above don't list paths: `SlackBuilder::exact()` searches back from the endpoint in
  the order of slack without credit and passes each arrival once per capturing pin, so many paths
  through the same pins cost no more than one. After the endpoints below the threshold it
  refines the next worst of each group until the group's worst can't change: WNS is exact also when met.
- Path enumeration needs exact bounds: an endpoint waits in the heap with its slack without credit, and
  when its turn comes `give_back()` works out the arrivals behind it again with the credit in each start.
- Required times and `Slacks::slack(vertex)` keep the pessimism, as one pin is on paths with
  different credits.
- SDC says nothing about any of this: the rules in `COMMANDS.md` are STA's choices.

#### 5.8.9 Electrical limits and the audit (STA-068)

- **Limits** (`search/limits.hpp`, `sta_limits`): max transition, max and min capacitance and max
  fanout, each against the tightest of the library pin's limit (or, for outputs, the library's default),
  the driving cell's, and those SDC sets on the design, clocks, cells, pins and ports. On one object the
  last command wins for the cases it names. SDC doesn't say which limit wins: these are STA's choices.
- **Audit** (`search/audit.hpp`, `sta_audit`): what is missing from the constraints or stands in the way of timing.
  `search::audit_kinds` lists the kinds. It still works, for the kinds that don't need slacks or delays,
  when a scenario can't be timed.
- **Coverage** (`search/coverage.hpp`, `sta_coverage`): the design's checks that no scenario times, each with one
  reason and the constraint behind it. What the graph has decides which checks there are, so they are the same in
  every scenario, also where a constant or a power state switches them off. The reason is found by going back from the check to the first pin that data or a clock
  gets to; exceptions are told from missing arrivals by working the arrivals out once more with every exception kept apart.
- All three work everything out when asked and save nothing.
- The multi-voltage kinds are in §5.11.5; drivers and receivers at different levels are among them.

#### 5.8.10 Path enumeration (STA-067)

- **k worst paths per endpoint**, by deviations ("sidetracks") on the timing DAG.
  - The GBA arrivals are exact prefix bounds, so a best-first search gives paths in
    exact slack order.
  - A path = endpoint + a chain of deviations. The cost of deviating at v to fanin u
    = `arr_best(v) − (arr(u) + delay(u→v))`. A heap holds the candidates; each popped
    path spawns deviations at vertices before its last deviation (Eppstein-style).
  - Tags are followed: a deviation must keep the endpoint's tag reachable (same clock
    edge and exception state).
- Queries: `-from/-through/-to` (pins, clocks, with rf), path groups, how many
  in all and per endpoint, distinct routes only, slack below and above a limit,
  scenarios, setup or hold.
- `TimingPath` = points (pin, rf, arrival, incr, slew, cap, fanout, derate, delta,
  mean/sigma, annotated flags) + launch/capture clock data + CRPR + uncertainty + check
  value + required + slack + scenario + GBA/PBA flag. This is the engine's form, used by
  reports without touching the database.
- How STA-067 builds it (`src/search/paths.hpp`; one scenario at a time, reports merge scenarios):
  - `find_paths(slacks, query)` starts from an endpoint's checks and walks back over
    `Arrivals::for_each_fanin`, the same list the arrivals are merged from, so the bounds
    are exact. A path taken gives one new candidate per way it didn't take before its own
    deviation: every path comes up once. A heap of endpoints per path group and analysis
    gives slack order; ties go by endpoint.
  - `-from` and `-through` need their own bounds: one pass over the design keeps the worst
    arrival per tag among the paths that match `-from` and have met the first k `-through`
    sets (met greedily, so a path has one k at each pin; one pin may meet several). `-to` and
    the path groups only choose checks.
  - `-from` matches a register's clock pin, an input, a clock's port when the clock is
    used as data, or the launching clock's edge; `-to` the endpoint or the capturing clock's edge.
  - `-distinct_routes` and `-slack_above` skip paths, which can be many: an endpoint is
    given up on after 10000, with a warning (STA-SRC-026).
  - Clock ways stop at the clock's own source: through a generated clock's master is for
    STA-070 (`-with_master_clocks`). Unconstrained paths with STA-071.
- **`sta_run`** (STA-069) brings timing up to date (incrementally, or from
  scratch with `-full`), then writes one `StaSnapshot` (§3.5.2) in one batch (LE-6) and
  returns its token:

  ```
  sta_run ?-full? ?-scenarios list? ?-no_paths?
      ?-count n? ?-per_endpoint n? ?-check list? ?-in_group names?
      ?-from|-rise_from|-fall_from objs? ?-through|-rise_through|-fall_through objs?...
      ?-to|-rise_to|-fall_to objs? ?-slack_below v? ?-distinct_routes?
      ?-path_recalc off|listed|worst? ?-delay_calculation? ?-max_violations n? ?-keep?
  ```

  The snapshot holds: a `StaSummary` per active scenario, path group and check;
  per scenario, path group and kind of check (as `sta_paths` lists them), the worst `-count` paths with at most
  `-per_endpoint` per endpoint, filtered by the other options, as `StaPath` and
  `StaPathStep` objects in report order, and as many of each clock's pulse width, period and skew checks as `StaClockCheck` objects; every violating check and DRV limit as a
  `StaViolation`, worst first, up to `-max_violations`; noise violations for scenarios
  with noise analysis (§5.10.4); and with `-delay_calculation`, a `StaDelayCalculation`
  on every cell-arc point. Missing options take their defaults from `StaAnalysis`
  (`keep_paths_per_group 10`, `keep_paths_per_endpoint 1`, `keep_checks both`,
  `max_violations 10000`), so a flow sets them once with `sta_set_option`.
- How STA-069 builds it (`src/results/`): `-path_recalc`, `-delay_calculation` and `-max_violations` come
  with what they store: `-delay_calculation` in `stored_calculation.hpp`, which works each arc's case out
  once for all paths through it, by the functions `sta_explain_delay` uses (`delaycalc/explain.hpp`), for cells
  and nets. `stored_path.hpp` turns a `TimingPath` into objects and back, and
  `sta_paths -stored` prints the result with the same printer as a fresh path, so a value
  the report shows has to be a field. Paths are found under a read view and written under a
  write view; `.stale` compares `Engine::timing_version()`, read before timing, with the present
  one. That version grows with every logged change of a class timing reads, never with the
  results' own classes. A deleted snapshot logs one entry per class: one per object would overflow
  the change log and make every engine start over.
- `sta_paths` enumerates from the engine with its own options (§5.13.2), first
  bringing timing up to date if anything changed. `-stored [get_sta_paths …]`
  prints path objects instead, from their stored values (marked stale when they are).
  Reports never write objects.

### 5.9 Variation (STA-110…114)

#### 5.9.1 User derates: `set_timing_derate` (STA-110)

- Options: `-early/-late`, `-cell_delay/-net_delay/-cell_check`, `-data/-clock`,
  `-rise/-fall`, `-static/-dynamic`, `-increment`, on the design, lib cells,
  instances, nets, or pins; SDC 2.2 adds `-min_period`, `-min_pulse_width`, the
  `-aocvm_`/`-pocvm_` guardbands and scale factors (§5.9.2–5.9.3), and
  `-pocvm_subtract_sigma_factor_from_nominal` (recorded, not applied; §5.4.5).
- Precedence: instance > lib cell > innermost block > outer blocks > design for cells;
  net > blocks > design for nets; per case (early/late, transition, clock/data, kind). Every
  `-increment` derate that covers the object is added to the base (multiplier
  `base + Σincrements`) rather than replacing it.
- `-dynamic` applies to SI deltas only; `-static` to the rest. Cell-check derates scale
  setup/hold values.
- Applied delay = base × derate (+ added override, §5.7.8) + SI delta ×
  dynamic derate. The report's `Derate` column shows the factor used.

How STA-110 builds it (`src/search/derates.hpp`; what users see is in `COMMANDS.md`, "Timing
derates"):
- `search::Derates` is per scenario (the mode's derates and the corner's libraries) and holds
  only factors: `DelayCalc` stays without them, as one arc can be on clock and on data paths.
  Everything that adds delays up takes them from `ClockArrivals::clock_delay()` or `data_delay()`.
- Clock arrivals are kept early and late, each with its own derates, all along the network: that
  is what CRPR (STA-066) takes the difference of at the common point.
- Refused with STA-SRC-019: the options of checks and analyses STA doesn't do (`-min_period`,
  `-min_pulse_width`: STA-065; `-aocvm_guardband`: STA-111; `-pocvm_*`: STA-112), and combinations
  without a clear meaning. Whoever adds one of those takes it out of `DerateBuilder::read()`.
  `-dynamic` alone is skipped in `apply()` until STA-122 has deltas to scale.

#### 5.9.2 AOCV (STA-111)

- **Tables come from Liberty or Tcl, not side files.** Liberty's `ocv_derate` groups,
  with `ocv_table_template` axes `path_depth` and `path_distance` (§5.1.5,
  `LibertyOcvDerate` objects), are the main source. The separate AOCV table files some
  tools read are defined only in licence-gated tool documentation, so STA doesn't read
  them (§0 "Sources for formats"; RES-01).
- **The corner's own tables** are `StaDepthDerate` objects, children of the corner made by the generated
  `create_sta_depth_derate`; STA's create and update checks (`STA-SCN-015`) want ascending axes, `values`
  sized `|depths| × |distances|` and at least one axis. Users with tables in another tool's file
  convert them with a short script.
- **Precedence:** a corner's table for the cell overrides the cell's Liberty `ocv_derate`;
  among the corner's, one naming the cell beats one for every cell, then the later wins. Each case (early or late,
  transition, clock or data) is settled on its own.
- **GBA depth** (`search/path_extents.hpp`): for data cells the least over the cell's arcs of `fwd_min(from) + d(arc) + bwd_min(to)`,
  the minimum depth from any startpoint and to any endpoint
  (two linear passes), each arc counting its Liberty `ocv_arc_depth` `d`
  (default 1, so plain stage counts when libraries don't set it). The minimum gives the most pessimistic derate. Clock cells use the
  stage count along the clock network from the clock's source to the sink or to where a branch leaves as data. A generated
  clock's network starts at its own source.
- **GBA distance:** the diagonal of the box around every cell that any path through c may go through, via linear
  bbox propagation from both sides. (Start and end locations alone wouldn't do: a path that wanders outside
  them would have a larger distance than its cells were given, and path-based slack could be worse than graph-based.) With no
  placement, distance = `aocv_default_distance`.
- **Kept factors:** each leaf and net has its own, for clocks and for data, so an arc's delay is the same whichever path is
  looked at, and CRPR and retraced ways need nothing new. After an edit the edges whose factor changed are timed again.
- **PBA:** depth = the sum of the path's arcs' `ocv_arc_depth`; distance = the diagonal of the path's
  cells' bounding box. A clock's way counts in the parts the GBA does: each generated clock's from its own source.
- Final derate = (AOCV derate if a table covers the object, else flat derate) ×
  `set_timing_derate -aocvm_guardband` + increments. 2-D lookup with linear
  interpolation; clamped (not extrapolated) beyond the table.

#### 5.9.3 POCV / SOCV / LVF (STA-112)

- **Per-arc variation:** mean μ (the nominal delay) and σ_early, σ_late, from LVF tables
  at the same (slew, load), or `ratio × |μ|` from the corner's `StaCellVariation` objects
  (`create_sta_cell_variation -corner c ?-cells list? ?-early_late e? ?-rf r? -ratio x`).
  LVF tables win over a ratio for the same arc; a ratio naming the cell beats one for every
  cell; of several, the largest counts. `statistical_timing auto` (the default) makes timing
  statistical when either says anything of some cell; with `on`, neither for any cell is an
  error (`STA-VAR-001`). Arcs and checks they leave out are exact, with a warning. When the
  cell's library gives it a distance group (`ocv_derate_distance_group`, §5.1.5), that table's factor at the path's
  distance (GBA: the bounding-box distance of §5.9.2; PBA: the path's) multiplies the cell's delay and its σ, as `-pocvm_guardband`
  does and on top of it: it stands for what varies from place to place, which moves the mean. (Public descriptions of the method
  multiply the two; early factors below 1 make no sense for σ alone.) Checks and nets have none. Side-file POCV
  coefficient formats aren't read, for the reason in §5.9.2. σ is
  derated by `set_timing_derate -pocvm_coefficient_scale_factor` and
  `-pocvm_guardband`.
- **Propagation (GBA):** an arrival carries (μ, σ²). Sum: `μ = μa + μd`,
  `σ² = σa² + σd²` (independent stages). Max/min of data arrivals: keep the worse
  μ and, apart from it, the larger σ², which bounds every path at each point after (keeping
  the one with the worse `μ ± n·σ` doesn't: another with a larger σ can overtake it).
  Clocks keep the way with the worse `μ ± n·σ` (n = `statistical_sigmas`, default 3), one real way.
  Endpoints below `shared_clock_credit_below`, or that may be their group's worst, get an exact slack from a
  search of their paths (`Slacks::exact_varied`), and `find_paths` is always exact.
- **Derates:** plain ones scale μ, `-pocvm_coefficient_scale_factor` σ, `-pocvm_guardband` both.
- **Latches:** what goes on through an open latch starts at `μ + n·σ` with σ = 0, so loops of latches settle.
- **Slack:** `μ_slack − n·sqrt(σ_slack²)` with
  `σ_slack² = σ_arrival² + σ_required² − 2·σ_common²`. The common clock segment appears
  fully correlated in the launch and capture paths, so its variance cancels (statistical
  CRPR). `σ_common²` is accumulated along the clock path to the common point.
- **Constraint and transition sigma:** LVF constraint σ adds to the check's variance.
- **Transitions** (`statistical_transitions`, on by default; `delaycalc/variation.hpp`, `carried()`): a stage's output slew
  deviates in step with its delay, by the LVF transition tables, or by the ratio where the delay's σ is by ratio. At each
  vertex the graph keeps, of the slew, its variance V and its covariance C with the arrival (with moments also the third
  central moments that have the slew in them). A stage whose delay grows by g and whose output slew by m per unit of input slew, and
  whose own deviations are d and s, adds d² + max(0, 2gC + g²V) to the arrival's variance and leaves V' = m²V + s² and
  C' = m(C + gV) + ds. What it adds depends only on what comes into it, so σ² still adds up edge by edge and the
  searches are unchanged; nets get a σ this way too. g and m are differences over one σ of the input slew towards less slack;
  a negative one counts as 0. Where ways meet the larger of each is kept, which bounds every way; `path_recalc` follows
  the path's own. Left out: checks' dependence on slews' variation, a mean shift of transitions, and
  `-pocvm_coefficient_scale_factor` on the slew's part. Nor is what the clocks share exact: a transition that varies at their common point
  counts in full after it in both, which is on the safe side. RES-08 found why it is needed.
- **Reports:** `sta_paths -columns sigma`, and a line of the slack for its standard deviations.

#### 5.9.4 LVF moments (STA-113)

- With `ocv_mean_shift`/`ocv_std_dev`/`ocv_skewness` data, arcs carry cumulants:
  κ1 = μ + mean_shift, κ2 = σ², κ3 = s³, where s is Liberty's `ocv_skewness` (the cube
  root of the third central moment, in time units; §5.1.5). Path cumulants add.
- The n-sigma quantile uses the Cornish–Fisher expansion
  `q = κ1 + √κ2·(n + (n² − 1)·γ_p/6)` with `γ_p = κ3/κ2^1.5` (late; early uses −n). It
  is limited to |γ_p| ≤ 1 for stability, with a warning count (`STA-VAR-015`), and to 2.35n/(n² − 1) (0.88 at n = 3);
  for n ≤ 1 the skewness term is left out. Within those limits q grows with κ2 and with κ3, whatever the other, so the
  larger of each where ways meet is a bound (§5.9.3). It stays one when the part that the clocks share is taken out
  later, whichever way that part's tail is; that needs the tighter limit.
- κ3 is kept counted against the slack (`search::Spread`): positive for a tail towards less slack. So the sums for data,
  both clocks and the check add up, and the shared clock part is taken away, as for κ2.
- `lvf_moments` is on by default: what a library has counts once read. `ocv_std_dev` is used instead of `ocv_sigma`;
  the mean shift is in the delay itself. An overridden delay or check gets no shift.
- Against Monte-Carlo SPICE: §9.8.

#### 5.9.5 Paths timed on their own (STA-114)

- `path_recalc off|listed|worst` (also `-path_recalc` of `sta_paths` and `sta_run`), in
  `search/path_recalc.hpp`.
- **listed:** time each reported path again. Slews follow the path (not worst-merged), so
  each stage's delay and slew are worked out again, and so is the check at its end. AOCV uses the path's depth and distance; POCV is
  summed along the path; CRPR is exact; clocks' ways, borrowed time and overrides are kept from the graph.
- **Crosstalk at the path's own time** (issue 255, from §9.9): `Engine::path_crosstalk()` gives a net's delta when the path alone
  switches it, at its latest arrival for setup and its earliest for hold, with its own transition; the neighbours keep the windows that the
  graph's last deltas had. A net's neighbours and their noise are solved once for a search, and the same switching isn't worked out twice.
- **worst:** per endpoint, enumerate paths by their graph slack until the next one's ≥ the best
  own slack found (own slack ≥ graph slack), with a cap `path_recalc_limit`
  (default 10 000; `STA-SRC-034` reports endpoints that hit it).
- A delay never gets worse than the graph's, which keeps that bound where a table isn't monotonic.
- Summaries, violations and pins' properties stay the graph's; a `StaPath` has both slacks.

### 5.10 Signal integrity (STA-120…124)

#### 5.10.1 Coupling and aggressor selection (STA-120)

- From the store, per victim net: coupling caps grouped by aggressor net, total `Cc_a`.
- Aggressor filter: `Cc_a / C_total(victim) ≥ crosstalk_min_share` (default 0.03). There is no limit on their number (issue 256).
- **Small neighbours**, those below it, are one aggressor together (§9.9): their couplings where they are, one ramp whose current is that of
  all of theirs (charge over the sum of charge / ramp). At each time a peak may be put at, they start when the best placed of them does, with
  `p·S₁ + 3·√(p(1−p)·S₂)` of the noise, at most `S₁`. `S₁` and `S₂` are the sums of their shares and of the squares, each share
  times the noise the neighbour can have there within its own windows over the best placed one's; `p` is `crosstalk_small_chance`
  (default 0.1; 0: quiet). One solve for all of them: solving each took 5 to 8 times as long on a design with many. Glitches leave them out.
- Exclusions: aggressors in a different `-physically_exclusive` clock group, constant (case-analysis) nets, and the user's
  `StaCrosstalkIgnore` objects (`create_sta_crosstalk_ignore -scenario s -nets nets
  -neighbours nets`). Clocks in `-logically_exclusive` groups are both there and do disturb
  each other; only paths between them aren't real.
- **Unknown neighbours** (a coupling with no net, as RC estimates before routing make): one
  aggressor for all of them, at any time, with the victim's own slew.
- **Timing windows:** per net, scenario and rf, `[earliest arrival, latest arrival]`
  of the driver from the previous iteration, for the start of its ramp, repeated every common step of the two
  clocks' periods (`si/windows.hpp`). Nets of asynchronous clock groups get infinite windows. `crosstalk_any_time` is an
  option.
- **Iteration:** pass 0 without deltas (coupling grounded) → windows → pass 1 computes
  deltas → re-time what changed → pass 2 recomputes windows and deltas. Stop at
  `crosstalk_passes` (default 2) or when the largest delta change is < 1 ps. Every update starts from
  pass 0, so that a result depends on the design alone; each pass keeps its own timing
  (`Engine::timing_`), so that an update works out only what changed in it, at the cost of memory for each.

#### 5.10.2 Victim network solver (STA-121)

- A linear victim network: the victim's RC network, driven at its driver node by a
  resistance (`R_d` from §5.7.3 when switching, `R_h` when holding). Aggressor coupling
  nodes inject current `Cc·dV_a/dt`, with `V_a` the aggressor's ramp (its canonical slew
  from timing; the early slew for worst noise). All coupling caps of the victim are also
  grounded in the matrix.
- **Holding resistance R_h** (`si/holding.hpp`): from the CCSN `dc_current` of the output's
  last stage (dV/dI over the tenth of the supply next to the held rail, on the side the noise
  is), else Liberty `steady_state_resistance_*`, else from `R_d` (§5.7.3) at the sharpest input of the
  NLDM tables (a held net's inputs are still). What holds the net depends on the cell's inputs, so it
  is the largest over the pin's stages or arcs. The first two are small-signal values: a transistor saturates on a
  large bump and holds it less, which is not counted there.
- **From `R_d`:** the driver of §5.10.3 whose transition takes as long as through `R_d` holds its
  net at the rail through about half of `R_d` (0.54 for 20 to 80 % thresholds), and through `1/(1 − h)` times
  that for noise up to `h` of the supply. The solver is linear, so a glitch is worked out with the
  resistance for half the supply, then for the height that gave, until the two agree within 2 % of the
  supply. Up to half the supply it is never less than the transistor's. Noise beyond the rail has the value at the rail.
- **Solver** (`si/victim.hpp`): a transient on `G + C/h` by a two-stage, L-stable, second-order
  Runge-Kutta method (Alexander 1977), both stages with the same matrix. Steps start at 1/50 of
  the ramp or of the largest Elmore delay after each corner of the ramp, and grow with the time
  since it, until every node is below 1 % of each receiver's peak. Against very fine steps on
  1500 random RC trees peaks are within 0.4 % and widths within 0.9 %, in 31 us each; backward
  Euler at 1/50 of the ramp takes 16 times as long (its fixed step crawls through the decay of a
  weakly driven net) and is within 1.9 %.
- **Matrix** (`parasitics/elimination.hpp`): nodes are eliminated fewest neighbours first, each
  one's resistors replaced by ones between its neighbours. In a tree none are made, so it is
  O(N); loops cost little more, so there is no separate mesh solver.
- **Closed form**, used to screen and to test: a lumped victim with an aggressor ramp of
  time `t_a` and `τ = R_h(Cc + C_v)`:
  - peak `V_p = V_a·(R_h·Cc/t_a)·(1 − e^(−t_a/τ))` at `t = t_a`;
  - decay `V_p·e^(−(t−t_a)/τ)`;
  - half-height width from `1 − e^(−t₁/τ) = ½(1 − e^(−t_a/τ))` and `t₂ = t_a + τ·ln 2`.

#### 5.10.3 Delta delay and delta slew (STA-122)

- Late analysis uses opposite-direction aggressors; early uses same-direction.
- **The driver** (`si/saturating_driver.hpp`): a transistor gives its full current until the net
  is within half of the swing of its new level, then less, by the square law, down to 0. Its
  current comes from the driver's own transition time, so there is nothing to characterize. A
  resistance `R_d` instead takes noise away while the net still has far to go, when a real driver is
  saturated and can't: delays were half of SPICE's, and up to 13 times too short for slow inputs.
- **The composite** at each receiver, with `v(t)` the noiseless waveform (the §5.7.4 response):
  `w(t) = v(t) + (u(t) − u₀(t)) ∓ Σ (n_a(t − δ_a) − n′_a(t − δ_a))`. `u` is the net as one capacitance
  that this driver charges while the aggressors inject theirs, `u₀` the same without them, in steps
  of 1/24 of the transition. `n_a` is the aggressor's pulse (§5.10.2, through `R_d`) and `n′_a` the same on one
  capacitance: the difference is what the wire's resistance keeps at the receiver.
- **Alignment:** every aggressor's peak as near to one common time as its window allows. Seven times are
  tried between the threshold crossing and 95 % of the transition (late), or 5 % and the crossing (early), then
  the worst one's surroundings, three times halved. Noise counts only while the victim's own
  transition is between 5 % and 95 %; what peaks later is a glitch (§5.10.4).
- Delta delay = crossing(w) − crossing(v). Delta slew = slew(w) − slew(v) (≥ 0 for
  late), applied to the receiver's slew and propagated.
- Deltas are applied to net arcs (with `-dynamic` derates). A **crosstalk column** in
  `sta_paths` shows them; `sta_crosstalk_nets` ranks nets by delta;
  `sta_explain_delay` shows the aggressors, their alignment and noise.
- With crosstalk on, `coupling_cap_factor` counts as 1: it stands in for what is worked out.

#### 5.10.4 Glitch analysis (STA-123)

- For each victim net held at 0 or 1 (four types: rise above low, fall below high, and
  overshoot/undershoot above high and below low), compute the bump at each receiver
  input from the aggressors (§5.10.2 with `R_h`).
- **Aggregation:** an aggressor's peak can occur anywhere in its window W_a (shifted by
  its peak offset). The worst total = max over t of `Σ{a : t ∈ W_a} V_p,a` (sweep line).
  With infinite windows, the sum of all. Aggressors of physically exclusive clocks are never summed;
  logically exclusive clocks both run, so theirs are.
- Only couplings between nets of the design count. An estimate's, to unknown neighbours, is for delays
  only: before routing it would fail many nets for noise nobody can place.
- **Threshold** per receiver pin: the Liberty `noise_immunity_*` table at the bump's
  width (and load), if present; else `hyperbolic_noise_*`; else a fraction of the
  receiver's rail, `glitch_min_height` (default 0.3·V; §9.5).
  `noise slack = threshold − height`.
- **Scope:** every receiver by default; `-endpoints` restricts to sequential data,
  async and clock pins (where a glitch is a functional failure).
- **Through gates** (`follow_glitches`): a glitch between the rails that is higher than its receiver bears is followed
  with §9.7's model, where the library has CCS noise stages on the arcs. It goes through the cone in order of level with one
  waveform for each driver and level, the envelope of what the driver's inputs give with their peaks together, and
  at each receiver the net's own glitch is added at the peak. Where the sum is no higher than the receiver's limit it
  has died out. It ends at the first pin of a register or clock gate, output port, net between two voltages, or gate whose library
  doesn't say what comes out, and fails as before; one that ends nowhere doesn't fail.
- `sta_glitches` reports net, receiver, type, height, width, limit, slack and the strongest
  neighbour, and with `-neighbours` what each neighbour adds.
  For scripts, `sta_run` stores the failing ones as `StaGlitch` objects with
  `StaNeighbour` children in its snapshot (`results/stored_glitch.hpp`), in scenarios with glitch analysis on.
- How it is built: `si/glitch.hpp` adds the pulses up, `si/glitches.hpp` works each net out and finds the
  limits, `Engine::glitches()` runs it on the last pass' arrivals and keeps nothing. The sum is
  highest with every peak at once, or with one aggressor at an end of its window, so only those
  placements are tried. The others are placed against that one, not against each other, so with three
  or more clocks of different periods the height can be too high, never too low.

#### 5.10.5 SI correlation decks (STA-124)

See §5.16.6.

### 5.11 UPF and multi-voltage (STA-130…133)

#### 5.11.1 Reading UPF (STA-130)

This reader and the power-intent classes are built in the `upf` extension (§3.6); its
commands take that extension's prefix. It looks names up in the hierarchy itself, not in
the flat netlist.

- Same interpreter mechanism as SDC (§5.4.1), one interpreter for the design:
  `read_upf file` and `upf_eval script`. Each command creates or updates
  power-intent objects (§3.5.2, children of the one `UpfPowerIntent`); a file is one undo
  step, all or nothing, as for SDC.
- Commands (IEEE 1801-2018 subset that affects timing; UPF's others are accepted, recorded,
  and warned about once): `upf_version`, `set_scope`, `set_design_top`, `load_upf`
  (`-scope`), `find_objects`, `create_power_domain` (`-elements`, `-include_scope`,
  `-supply`, `-exclude_elements`), `create_supply_port`, `create_supply_net`
  (`-domain`, `-reuse`, `-resolve`), `create_supply_set` (`-function`, `-update`),
  `associate_supply_set`, `connect_supply_net` (`-ports`, `-pins`, `-pg_type`),
  `connect_supply_set`, `set_domain_supply_net`, `create_power_switch`
  (`-input_supply_port`, `-output_supply_port`, `-control_port`, `-on_state`,
  `-off_state`), `add_port_state`, `create_pst`, `add_pst_state`, `add_power_state`
  (`-supply_expr`, `-logic_expr`, `-state`, `-update`), `add_supply_state`,
  `set_level_shifter`, `set_isolation`, `set_isolation_control`, `set_retention`,
  `set_retention_control`, `map_level_shifter_cell`, `map_isolation_cell`,
  `use_interface_cell`, `set_port_attributes` (`-driver_supply`, `-receiver_supply`,
  `-repeater_supply`), `set_design_attributes`, `create_logic_port`,
  `create_logic_net`, `connect_logic_net`, `name_format`, `set_variation`.
- Names resolve against the design's hierarchy, from the current scope (`set_scope`); one
  that isn't there is an error. So is a command that isn't UPF's, as in SDC.
- Objects say what the file says, with nothing worked out: supplies are STA's (§5.11.2).

#### 5.11.2 Supply resolution (STA-131)

`power::Supplies` (`src/upf/supplies.hpp`), kept by the engine and worked out again when the
netlist, a leaf's cell or the power intent changes; shown by `sta_supplies` and properties.

- A supply is a set of connected supply nets, supply ports and supply set functions; a net
  and a port of one name are one. A supply set's function without a net is a supply too,
  since power states can give it a voltage. A netlist's power net that the power intent
  doesn't have is a supply by itself, so a design without UPF can have voltages too.
- Each leaf instance → its power domain (the most specific `-elements` match, less
  `-exclude_elements`) → primary supply set (power/ground nets).
- Each instance pg_pin is connected to a supply, in this order: explicit
  `connect_supply_net -pins`; connections by `-pg_type`, the most specific first; netlist PG
  connections (DB pins matching pg_pins, §5.2); for retention, isolation, level-shifter and
  power-switch cells and always-on cells' backup pins, the strategies' supplies; the
  domain's primary supply by `pg_type`.
- A strategy's cells are those its `-instance` names; others are matched by the domains of
  the cells that their signal comes from and goes to. A level shifter without supplies of
  its own has those of its driver and its receiver. A backup pin that nothing decides stays
  unknown (`STA-UPF-007`) rather than guessed.
- Each signal pin's rail comes from its Liberty `related_power_pin`/`related_ground_pin`
  through that mapping. Ports use `set_port_attributes -driver_supply/-receiver_supply`,
  else the top domain's primary supply.
- Supply nets through power switches take the input supply's voltage when the switch is
  on in the power state (§5.11.3): `Supply::switches` says which switches feed one.

#### 5.11.3 Power states and scenario voltages (STA-132)

- A mode selects a power state (`create_sta_mode -name m -power_state NAME`, a state from
  `add_power_state` on the top domain or supply sets, or a PST state). That gives every
  supply net ON (with a nominal voltage) or OFF.
- A corner overrides voltages per supply net (`StaSupplyVoltage` objects:
  `create_sta_supply_voltage -corner c -name VDDL -voltage 0.6`), else SDC
  `set_voltage` in the mode, else the state's nominal value.
  UPF `set_variation` ranges aren't checked against these.
- **OFF domains:** their instances' outputs are not startpoints, their inputs are not
  endpoints, and their arcs are disabled. An isolation cell whose source domain is OFF
  gets its enable's active value as a case constant (from `set_isolation
  -isolation_signal/-isolation_sense`), so its output is constant (`-clamp_value`).

How it is built:
- `src/upf/voltages.{hpp,cpp}`: `PowerState` (each supply's state in one named state) and
  `voltages` (each supply's at a corner, with what said so). A supply nothing mentions is
  taken as on; a switch output nothing mentions is off when every switch feeding it has its
  input off.
- `Engine::power_state(view, mode)` keeps the mode's by its name and the `Supplies` it is for.
- `ModeArcs` takes it: `off(v)` where a pin's power or ground is off, so that no transition
  is there, the arcs are cut (`ArcCut::Why::off`) and checks go; and an isolation cell whose
  source pin is off gets its enable as a constant (`Constant::Origin::power`), from the
  cell's function where that has a holding value, else from the strategy's sense; but not one that a
  constant of the mode or the netlist gets to.
- `sta_voltages` prints both, by scenario.

#### 5.11.4 Multi-voltage timing (STA-133)

- **Library selection per instance and corner:** a library containing the cell whose
  `voltage_map` value for each of the cell's rails equals the instance's rail voltage
  (±1 mV). For multi-rail cells (level shifters), every rail must match.
  `power::LibraryChooser` (`src/upf/library_choice.*`) chooses; `Engine::scenario_binding`
  gives each scenario the corner's binding with the chosen cells (`graph::with_libraries`),
  or the corner's own object when no supply has a voltage or none changes a library.
- **Voltage exceptions.** A corner's `StaVoltageException` names library cells or instances that have the
  nearest of the corner's libraries where none is for their voltages, for IP whose timing doesn't matter
  (`power::VoltageExceptions`). `CornerBinding::other_voltage` has the leaves that got one, for the reports. They keep
  their supplies, so power states, level shifter checks and net crossings are as without; only `STA-UPF-025` isn't an error there.
- **Between library voltages only after analysis.** An instance whose rail voltage has
  no exact library is timed by interpolating between two bracketing libraries (same
  cell, all other rails equal) only when `voltage_scaling interpolate` is set **and**
  a `StaVoltageModel` (§5.11.6) covers those libraries and that voltage. There are no
  default margins or gap limits: every number used comes from an analysis of the
  user's own libraries. Otherwise it is an error (`STA-UPF-021`, naming the libraries
  and voltage and the command to analyse them). `voltage_scaling` is `exact` by
  default, so designs whose rails all have exact libraries need no analysis.
  IR-drop-aware timing (per-instance voltages, RES-05) goes through the same gate.
- **How it interpolates.** `delaycalc::InterpolatedCell` is a cell with tables of its own, which
  has the points of both libraries' tables and at each what their lookups give in between, so the
  libraries may have different points. Everything that reads a cell then times it, and the same cell at the
  same place is one object (`Engine::timed_cell`), which is how incremental timing sees that a
  voltage or model changed. The two have to have the same thresholds, arcs and tables. The model's `method` says how: `log`
  (`d(V) = d1·(d2/d1)^((V − V1)/(V2 − V1))`, linear when either value is ≤ 0, since
  50 % delays can be negative at slow input slews) or `linear`, chosen by the analysis
  as the one with the smaller p95 error. Constraints, capacitances and sigmas are
  always linear. Output currents (CCS) are interpolated as the times each fraction of the
  charge takes; CCS noise stages are left out. Limits are the stricter library's.
- **Margins from the model.** An interpolated delay or slew `d` is taken as
  `d + late_margin·|d|` for late analysis and `d − early_margin·|d|` for early analysis (a
  delay may be negative), with the margins the model measured (§5.11.6). On SKY130 interpolation errs slow at about
  90 % of points (RES-05, §9.2), so the early margin is the one that matters for hold;
  the model measures both, since other libraries may differ.
- **Range.** A voltage outside the model's validated range, or a bracket wider than its
  `max_gap`, is an error, not an extrapolation.
- `sta_voltages` counts the interpolated cells by voltage and bracket, with the method and
  margins, and says how many have constraints, which get no margin.
- **Cross-domain nets:** a driver at `V_d` and a receiver at `V_r`. The receiver's
  arrival is at `p_r·V_r` on the driver's waveform (0 → `V_d`). For a ramp:
  `shift = (p_r·V_r − p_d·V_d)/V_d · S` (rising; mirrored for falling). If
  `p_r·V_r ≥ V_d`, the receiver never switches: an error (`STA-UPF-025`), as an infinite delay
  would only show in some endpoint far away. `power::net_crossings` has each such edge's place in the
  driver's swing, with grounds that differ too; the wire's response is measured there, not only a ramp's.
  SPICE correlation validates this model (§5.16).
- **Level shifters and isolation cells** time as ordinary cells through their Liberty
  arcs. Their enables take case values from power states (§5.11.3).

#### 5.11.5 MV checks and report (STA-133)

The audit's multi-voltage kinds and `sta_voltages ?-verbose?` report:

- domains, supplies, voltages per scenario, and power states;
- missing level shifters: the voltage difference across a net exceeds
  `set_level_shifter_threshold` (`-voltage`/`-percent`, default 0) with no level
  shifter, in a direction `set_level_shifter_strategy -rule` asks for (both thresholds
  have to be passed: each is 0 by default);
- level shifters in the wrong direction, outside `input/output_voltage_range`, or whose
  input's supply isn't at its driver's voltage;
- missing isolation (a source domain can be OFF while the receiver's is ON, with no
  isolation cell), in any power state of the design; seen through level shifters;
- always-on cells on switched supplies: those a power switch feeds. An isolation cell's
  may be, when what it drives goes off with it;
- power pins that the netlist and the power intent put on different supplies.

They are kinds of `sta_audit` (`upf/voltage_checks.hpp`): `level_shifter_missing`,
`level_shifter_wrong`, `isolation_missing`, `always_on_switched`, `supply_mismatch`. `set_variation` ranges
aren't checked: a power state's range already gives the voltages of early and late analysis.

#### 5.11.6 Voltage models: analysing interpolation before using it (STA-134)

A `StaVoltageModel` records how accurately a set of libraries interpolates in voltage.
It is made by analysis, or by `sta_set_voltage_model`, the command that a model file
written by analysis holds (below). Generated `create_sta_voltage_model` is off, and an
update check lets users raise its margins but never lower them or widen its range.

| Field | Meaning |
|---|---|
| `library_names` | the libraries, sorted by voltage, that differ only in those rails' voltage (same cells, process, temperature and thresholds; checked); by name, because libraries aren't saved (§3.5.1) |
| `library_files`, `library_hashes` | each library's file name and the SHA-256 of its contents when the model was made |
| `rails`, `voltage_min`, `voltage_max` | the rails that change, all together (a cell's supply and its wells are several names in `voltage_map`; empty where cells have no `pg_pin`s and `nom_voltage` counts), and the validated range |
| `source` | `leave_one_out` or `spice`; for SPICE, the run directory (correlation runs are results and aren't saved) |
| `made_by` | the command that made it (kept when the model is written and set again) |
| `method` | `log` or `linear` (the smaller p95 delay error) |
| `max_gap` | the widest bracket the analysis measured |
| `delay_*`, `slew_*`, `constraint_*`, `capacitance_*` | median, p95, max error and the share of points interpolated too high, over all inner voltages. Delays and slews are relative to max(real, 10 ps), capacitances to the real value; constraints are times |
| `early_margin`, `late_margin` | p95 of the one-sided error that makes early (late) analysis optimistic, for delays and slews: the largest at any voltage, as a fraction of the interpolated value, which is what timing has |
| `cells`, `points` | what was measured |

Two ways to make one:

- **`sta_analyze_voltage_scaling -libraries libs ?-cells pattern?`**: the
  leave-one-out check of RES-05, in C++. Each inner library is predicted from its
  neighbours at its own index points and compared. It needs three or more libraries;
  with two it fails and points to the SPICE check. The rails must change together: with
  libraries that differ in two of them apart, one of the two has to be held. It measures brackets twice as wide
  as the ones used in timing, so its margins are conservative. It takes seconds and
  reads only the library objects.
- **`sta_run_spice_library_check -voltages`** (§5.16.9), given voltages between the
  libraries', at least one in each bracket from the lowest to the highest measured: SPICE values at those voltages are the truth, so the model measures exactly the
  brackets used in timing, and also how far the libraries themselves are from the
  SPICE models.

Each run replaces any earlier model for the same libraries and rails. `sta_show_voltage_models`
prints them.

**Checking the libraries.** `liberty_read` records each library's SHA-256. A model
applies only while every library it names is loaded with the hash it was made with; when
one differs, interpolation through that model is refused with `STA-UPF-022` (the library,
the hash the model expects, and the command to run the analysis again). This holds for
models saved in a `.led` file and for models set by `sta_set_voltage_model`.

**Using a model in other designs.** A model describes libraries, not a design, so it can
be kept beside them. Like every file STA writes for itself (§4.9), a model file is Tcl:

- **`sta_write_voltage_models file ?-libraries libs?`** writes the models (all, or those
  covering the given libraries) as one `sta_set_voltage_model` command each, after a
  comment naming the STA version and the date.
- **`sta_set_voltage_model -libraries libs -library_hashes hashes -rails r -range {min max}
  -method log|linear -max_gap v -statistics {quantity {median p95 max too_high} ...}
  -early_margin m -late_margin m -cells n -points n -source leave_one_out|spice
  ?-library_files files? ?-run_directory d? -made_by command`** makes the model, replacing any for the same
  libraries; it is one undo step and all or nothing. Read a file with `source`.
  Arguments are checked (`STA-UPF-023`: missing or out-of-range values, statistics
  inconsistent with the margins). A library that is loaded must have the hash given
  (`STA-UPF-022`); one that isn't loaded yet is checked when it is.

The command is open to anyone, so a model typed in or edited by hand is possible. That is
a deliberate act by the owner of the file, not a default, and `sta_show_voltage_models`
shows each model's `source` and `made_by`, so its origin is visible.

### 5.12 Incremental timing (STA-090…092)

#### 5.12.1 Change sources (STA-090)

| Source | Detected by | Effect |
|---|---|---|
| Instance create/delete | listener (Instance) | at the end of the top: add/remove flat instance, pins, arcs; nets touched dirty; else a full re-link |
| Instance reference change (resize) | listener UPDATE + compare the leaf's cell | a cell alike: that leaf bound again, its delays, checks and its nets' loads dirty; else a full re-link |
| Instance rename | UPDATE, same reference | names only (index update) |
| Pin create/delete/net change | listener (Pin) + compare cached net | in the top: nets on both sides dirty, the load's edges come from other drivers; else a full re-link |
| Net/Port create/delete/update | listener | a net at the end of the top: followed; else a full re-link |
| Placement move | listener (Placement) | none, unless it places another leaf (RC is the extractor's or the RC estimation extension's job; STA sees their `NetParasitics` changes) |
| Hierarchical Schematic edit | listener (parent chain) | every occurrence of that Schematic |
| `everything` (read_db, read_verilog, …) | listener | full re-link at the next update |
| `NetParasitics` create/update/delete | listener | that net in that RC corner: π model, delays of its driver and loads |
| Constraint objects (SDC commands, `update_sta_*`, `delete_sta_*s`, undo) | listener (Sta* constraint classes) | see below |
| Annotations, options (`StaAnalysis`), derates, OCV objects | listener | delays (a scope) or everything |
| Library objects, corners, modes, scenarios, power intent | listener | full re-bind for what they touch |
| Result objects (STA's own writes) | listener | ignored |

Every STA input reaches the engine the same way, through the mutation listener, whether
it came from an SDC command, a generated `update_sta_*`, a delete or an undo. An UPDATE
entry doesn't say which field changed, so the engine compares the object with its
compiled form to decide the scope. Each input class has an invalidation function (a unit
test checks every input class has one):

- A clock change (create, waveform, latency, uncertainty, propagated) dirties that
  clock's network and every arrival tagged with it.
- I/O delay, load, drive and input transition on a port dirty that port's fanout cone.
- Case analysis and disable_timing dirty the edge enables and constant propagation from
  those pins, then the fanout cone.
- An exception change dirties the cones of its `-from/-through` points and its
  endpoints.
- Derates dirty the delays of the affected objects.

#### 5.12.2 Algorithm (STA-091)

- **Graph patch:** `TimingGraph::follow()` gives the graph of a netlist that follows
  the last one, equal to a new one, levels included. Edges are numbered by the pin they
  lead to, so a reconnected load keeps its edge's number and only where that comes from
  changes. Levels are worked out again from the vertices whose edges changed. The graph
  is built anew when a load gets another number of drivers, and when there is a loop.
- **Values over a patch:** `graph::difference()` gives how many vertices, edges, nets and
  instances two graphs of one link share, and which edges and nets differ among those.
  Values of the shared part are kept, the rest is worked out, and so is what the edges
  that differ lead to and what drives their nets. With none (`nullopt`), all is worked
  out. Clocks are worked out in full when a cell with a clock is added or deleted.
- **Resize:** another cell alike changes neither the netlist nor the graph, only the
  leaf's cell (`LeafCells`) and its corner bindings (`graph::rebind()`). Delays and
  slacks compare the bindings they last used with the new ones (`rebound_leaves()`), and
  start from the leaves that differ. A mode's arcs and derates count on the leaves'
  cells only where a setting names a library cell, and are then worked out again and
  compared.
- **Each step updates its last result.** `DelayCalc`, `ClockArrivals`, `Arrivals` and
  `Slacks` each have an `update()` beside `run()`. It takes the last result and what
  changed in the steps before it, gives the next result, and says what changed in it.
  It is equal to `run()` bit for bit.
- **Dirty seeds come from comparing.** A step reads its constraints again and compares
  them with what its last result read; that costs O(constraints), not O(design), and
  needs no rule per command, so a new way to change an input can't be missed. Changed
  RC networks come from the parasitic cache's list of dirty nets.
- **Forward:** a queue by level. A vertex worked out again is compared bitwise with
  what it was; only a difference goes on to its fanout. Exact comparison is what keeps
  incremental results identical to a full run (§5.12.3). Each level's batch runs in
  parallel.
- **Backward:** required times from changed checks, arrivals and delays, in reverse
  level order, with the same early termination.
- **In full:** a step runs in full when what it compares isn't local: a graph that
  doesn't follow the last one; another option or derate; other clocks; other exceptions or
  input delays, or a way to match exceptions that no path had; a change that gets to a latch that
  passes data on, whose loops are solved together; another check or clock pair. So does
  one that would work out more than `inc_full_threshold` (default 30 %) of the vertices.
- **CRPR:** an endpoint's slack without pessimism is kept beside the one with it, and
  forgotten wherever a change leads to. Which endpoints are gone back from is decided
  anew each time, so the outcome is a full run's.
- **Results stay immutable.** A result nobody else holds is moved into the next one and
  changed there; one that someone holds is copied first, so a reader never sees it
  change. The engine lets go of the later steps' hold on the earlier ones before it
  updates them.
- **Summaries:** WNS and TNS are worked out from the endpoints when asked for
  (O(endpoints), cheap), never as a running sum, whose rounding would differ from a
  full run.
- **Lazy:** nothing propagates until a query or `sta_run`. A query that needs
  only a local value (a pin's arrival) still runs the whole pending update, because
  correctness comes first.

#### 5.12.3 Proof by test (STA-092)

A randomized harness (fixed seeds): build a design, time it, apply 200 random edits
(resize, reconnect, add/remove buffer, move, re-annotate RC, change I/O delay, case
analysis, exception, clock latency). Constraint edits are made in three ways at random:
the SDC command, the generated `update_sta_*`/`delete_sta_*s`, and `undo`/`redo` of an
earlier edit. After each, the incremental results (every vertex's arrivals, slews,
required and slack, in every scenario) must equal a from-scratch run bit for bit. A benchmark measures single-edit latency on the large designs (§4.8).

How STA-092 builds it:
- `IncrementalEdits.SameAsAFullRun` (`tests/unit/incremental_test.cpp`): two seeds of 200
  edits on each of three generated designs, one with registers, one with latches too and one with
  a block used twice, without and with crosstalk. Each read is of one of two scenarios. A new engine
  gives what to compare with. `STA_SEEDS=60` for a longer search.
- The designs are generated, so that a seed also varies the logic; `edit()` names every kind
  of edit.
- `Incremental.FollowsEachDependency` and those after it change one input at a time.

### 5.13 Reports (STA-070…072)

#### 5.13.1 Framework (STA-070)

- `report::Table`: sections with the same columns, `digits` (default 3), and names in
  the last column, so long ones never move the numbers or need wrapping. Output
  goes to the console, or `-file f ?-append?`.
- Every report starts with the command as given, the design, scenarios and units, and STA's
  version and the date, a line each.
- Reports have layouts, words and option names of our own, not another tool's.

#### 5.13.2 `sta_paths`

Options: `-from/-rise_from/-fall_from`, `-through/-rise_through/-fall_through`
(repeatable), `-to/-rise_to/-fall_to`, `-check {setup hold pulse_width period skew}`, `-in_group`, `-scenarios`,
`-count`, `-per_endpoint`, `-distinct_routes`, `-slack_below`, `-slack_above`,
`-split_by {group scenario}`, `-with_clocks`, `-with_master_clocks`, `-split_nets`,
`-columns {slew load derate}`, `-list`, `-digits`, `-file`, `-append`.

By default every kind of timing check is reported, each in a list of its own with its own `-count`,
so that no failure is missed because another's slack is worse: setup, recovery, clock gating, data
against data and no-change, the hold side of each, and the clocks' pulse widths, periods and
skews (`search::check_pulses()`). A table before them gives each kind's worst. A new kind of check gets
a list here too. `sta_clock_pulses` stays as the short table of the clocks' checks.

`COMMANDS.md` shows a path. Its parts, in order:

- What the path is: start, end, clocks, check, slack, scenario, group, status.
- The data path, whose total starts at zero: a row per cell, with the cell's and the wire's
  delay and the fanout in columns of their own. `-split_nets` gives each net a row.
- With `-with_clocks`, the start and the end clock path. Cells of both are marked `shared`.
- The slack, as signed amounts that add up to it: the time between the clock edges, the data path,
  input and output delays, clock skew, the credit for the shared clock path, uncertainty and
  the check.

Rules:

- **Everything adds up**, and is tested: each total is the one before plus the row's delays,
  and the slack's lines give the slack.
- Delays include their derates. A row that shows a derate has one delay, so the
  derate column splits the nets.
- What later issues add follows this: crosstalk deltas, annotated delays and cells' variation
  as columns or properties, and corrections to the slack (time borrowed, statistical
  adjustment) as lines of it.
- `-list` gives one line per path.

**How STA-070 builds it** (`src/report/`): `table.hpp` has the tables and
number format every report uses; `paths.hpp` prints `search::find_paths()`' paths.
Unconstrained paths
(`time_unconstrained_data`) end where nothing is checked: `PathQuery::unconstrained`. Units are the mode's `set_units` where it chose other than the defaults, else the
session's: Layout Engine has units of its own that `set_units` doesn't change.
`-count` defaults to `-per_endpoint`, and both count in each
list. There is one, over all scenarios and path groups and ordered by slack, unless
`-split_by` splits it (decided in review).

#### 5.13.3 Other reports (STA-071)

Each command is named after what it shows (§4.9):

| Command | Shows |
|---|---|
| `sta_failures` | Everything that fails, by kind of check |
| `sta_summary` | Per scenario and path group: worst slack, the sum of the negative ones, violating endpoints, worst hold; limits broken; glitches |
| `sta_limits`, `sta_audit`, `sta_coverage` | §5.8.9, done; nets without RC and unchecked endpoints are kinds of the audit |
| `sta_clock_pulses` | §5.8.7, done |
| `sta_clocks` | The clocks: period, edges, sources, and what they were generated from |
| `sta_clock_skew` | Each clock's latencies and the skew between its registers |
| `sta_explain_delay -from -to` | How a delay is worked out, done |
| `sta_net` | A net's driver, loads, RC and delays |
| `sta_exceptions ?-unused?` | The timing exceptions and what each one covers |
| `sta_constants` | Pins held at a constant, and where it comes from |
| `sta_cut_arcs` | Arcs that aren't timed, and why |
| `sta_units` | The user units |
| `sta_show_scenarios` | §5.5, done |
| `sta_shared_clock -from -to` | The clock path two registers share, and the credit for it |
| `sta_depth_derates` | The table derates in use, by depth and distance |
| `sta_glitches`, `sta_crosstalk_nets` | §5.10, done |
| `sta_voltages` | Supplies, domains and interpolated timing (§5.11) |
| `sta_message_counts`, `liberty_report` | Done |

**How STA-071 builds it:** `sta_depth_derates` and `sta_voltages` come with what they show; the others are done.
- `request.hpp` has the options and first lines the small reports share. Those per mode use the mode's
  first active scenario.
- `sta_failures` and `sta_summary` take the lists of `limits`, `pulses` and `glitches` (`CheckLists`) and
  `search::class_slacks()`: each endpoint's worst slack by class of check.
- Nothing is saved: each report works its own part out when asked. `ModeArcs::cuts()` builds the mode's arcs again
  with a record of why, and `sta_exceptions` times the mode again with `ArrivalOptions::every_exception`, where a
  false path is a tag like others instead of an end, so that what it matches can be counted.

#### 5.13.4 LE integration (STA-072)

`sta_write_report_tables ?snapshot?` fills LE report tables (source
`sta`: `sta_summary`, `sta_failures`, `sta_paths`) for the Reports panel and CSV from a stored snapshot, replacing STA's previous tables. Session-only.
`results::violations` collects a scenario's violations for `sta_run` from the functions `sta_failures` lists its own with. `-no_paths` alone stores none: they cost more than an update after an edit.

### 5.14 C++ API for other extensions (STA-100)

Other extensions use STA through three layers:

1. **The generated database API** for every STA object (§3.5): any extension in the
   build reads `view.root().get_sta_clock(id)`, iterates a mode's clocks, finds
   `LibertyCell`s, or reads a `StaPath`'s points, with no STA headers or linking.
   Extensions can also make STA inputs through the generated `WriteView` members (an
   optimizer adding a `StaDerate`, for example), and STA picks them up through
   its listener.
2. **Computed properties** (LE-5) through LE's property API, for the occasional value
   (`.sta_setup_slack` of one pin) in the same way Tcl reads it.
3. **`sta::Timing`** (`include/sta/timing.hpp`) for fast, typed, bulk access to values on the
   engine's graph (an optimizer reading slacks of a million pins) and timing updates.

Public headers (`include/sta/`) include only the standard library and
`<le/extension.hpp>`. Everything else is private.

`docs/API.md` describes the third layer. How it is built (`src/api/`):

- `Timing::update()` gives a `TimingResults`: the linked netlist and each active scenario's `Slacks`,
  which are immutable and shared. So reading values never updates, takes no lock and needs no second
  set of functions for use inside a view. What it costs: an update copies what somebody still holds.
- `update()` opens its own view, `update(view)` uses one that is open. The first inside a view would deadlock; Layout
  Engine's lock check stops debug builds there (`TimingApiDeathTest`).
- A `Pin` is the flat pin's number. `same_pins()` compares the netlists the results hold.
- Database places are Layout Engine's `OccurrenceOf<PinId>`; there is no type of our own for them.
- `Timing::run()` is `sta_run`. Whole paths and violations are read as its objects, so the API has no second form of
  them or of the options that choose them.
- `arrivals()` gives one value for each launching clock edge, since an arrival counts from its own edge: one number over
  several clocks would mean nothing.
- Listeners are called by `update()` and `results::run()` once their views are closed, each with what it hasn't been given
  yet (timing version, design, scenarios). They aren't called for updates they make themselves.
- Results are SI.
- **Consumer test:** `sta_tests` goes through `Timing::of(session.handle())`. `examples/slack_history`, a
  small extension that depends on sta, exercises `Timing::of(ctx)`, the include path and linking; CI adds it to
  the project with `le add` after sta's own tests.
- **`estimate_resize`** needs a view and results that are up to date: the RC networks are the engine's, which follow
  the database, and not part of the results. `delaycalc::WhatIf` times the drivers and loads of the cell's nets, the
  cell and one more level of cells again, with the same functions as `DelayCalc` (`delaycalc/edge_timing.hpp`), so near the cell it is what the resize
  gives. `search::what_if()` takes the changes through the arrivals there and compares them with the required times as they are.
  The other cell must be `netlist::alike()`, so the graph and its arcs hold for it too.

### 5.15 Tcl command catalogue

All commands start with `sta_` and register help. Times and caps are in user units (§4.2).

Commands follow the naming rule of §4.9: STA computes (`sta_run`), reads
and writes files (`sta_read_*`, `sta_write_*`) and prints (§5.13.3); LE's
generated commands make simple inputs and read everything.

**STA's own commands**

| Area | Commands |
|---|---|
| Setup | `liberty_read`, `sta_bind`, `sta_supplies`, `sta_voltages`, `sta_use_scenarios`, `sta_reset` |
| Constraints | `sta_read_sdc`, `sta_sdc_eval`, `sta_write_sdc`, `read_upf`, `upf_eval` (the upf extension's) |
| Parasitics | none: LE's `read_spef`/`write_spef` (LE-14) and the generated `get_rc_corners`/`get_net_parasitics`; a net's `.sta_rc_source` (STA-050) |
| Variation | `create_sta_depth_derate`, `create_sta_cell_variation`, `sta_depth_derates` |
| Timing | `sta_run` (computes, then writes a `StaSnapshot`, §5.8.10) |
| Options | `sta_set_option` (updates `StaAnalysis`; read options with `report_properties sta_analysis:sta`) |
| Reports | §5.13.3, `sta_write_report_tables` |
| SPICE | `sta_write_spice_decks`, `sta_run_spice_correlation`, `sta_read_spice_correlation`, `sta_show_spice_correlation`, `sta_run_spice_library_check` |
| Voltage models | `sta_analyze_voltage_scaling`, `sta_show_voltage_models`, `sta_write_voltage_models`, `sta_set_voltage_model` |
| Messages | `sta_mute`, `sta_unmute`, `sta_set_message_limit`, `sta_message_counts` |

**Generated by LE for STA's classes, and how STA uses them**

| Commands | Used for |
|---|---|
| `create_sta_corner`, `create_sta_mode`, `create_sta_scenario`, `create_sta_supply_voltage`, `create_sta_delay_override`, `create_sta_transition_override`, `create_sta_check_override`, `create_sta_crosstalk_ignore`, `create_sta_spice_setup` (and its `create_sta_spice_*` children) | Making simple inputs, validated by STA's create checks (LE-6) |
| `current_sta_scenario`, `current_sta_mode` (LE-8) | The scenario computed properties read; the mode that short tokens (`sta_clock:CLK`) resolve in |
| `get_sta_<type>s` for every class (`get_sta_paths`, `get_sta_summaries`, `get_sta_violations`, `get_liberty_cells`, `get_sta_clocks`, …), `get_properties`, `report_properties` | Reading anything, including the results of the last `sta_run` |
| `update_sta_<type>` (input classes, editable fields only) | Editing an input; `update_sta_snapshot -keep` |
| `delete_sta_<type>` | Removing inputs (`delete_sta_clock` deletes a clock) and results |
| `delete_net_parasitics` (LE-9) | Removing RC |

`sta_set_option` keys and defaults (fields of `StaAnalysis`, so also readable as
`get_properties sta_analysis:sta .crosstalk`; documented in `docs/COMMANDS.md`):

- Linking: `link_allow_black_boxes false` (`sta_bind -allow_black_boxes`, STA-020).
- Delay calc: `delay_calc_model auto`, `wire_delay_model two_pole`,
  `table_extrapolation_warn 0.25`, `coupling_cap_factor 1.0`,
  `ignore_tristate_enables false`, `async_pin_to_output_paths false`,
  `liberty_k_factor_scaling false`.
- Clocks and checks: `clock_lcm_limit 1000`, `latch_max_iterations 10`,
  `time_unconstrained_data false`.
- CRPR: `shared_clock_credit true`, `shared_clock_credit_edges same`, `shared_clock_credit_below 0`.
- Variation: `aocv_enabled false`, `aocv_default_distance 0`, `statistical_timing auto`,
  `statistical_sigmas 3.0`, `statistical_transitions true`, `lvf_moments true`, `path_recalc off`,
  `path_recalc_limit 10000`.
- SI: `crosstalk false`, `crosstalk_passes 2`, `crosstalk_min_share 0.03`,
  `crosstalk_small_chance 0.1`, `crosstalk_any_time false`, `glitches false`,
  `glitch_min_height 0.3`.
- Multi-voltage: `voltage_scaling exact` (`interpolate` needs voltage models, §5.11.6;
  margins and limits have no defaults).
- Incremental: `inc_full_threshold 0.3`.
- Reports: `report_digits 3`.
- Results: `result_retention 1`, `keep_paths_per_group 10`, `keep_paths_per_endpoint 1`,
  `keep_checks both`, `max_violations 10000` (defaults for `sta_run`).

### 5.16 SPICE correlation (STA-080…085, STA-124)

Correlation is a user feature: the user supplies their own (proprietary) device models
and cell netlists. STA writes decks, optionally runs the simulator, and compares.

#### 5.16.1 Setup (STA-080)

The simulator setup is a `StaSpiceSetup` input object (root), made with generated
commands so it can be inspected and edited like any other:

```
set setup [create_sta_spice_setup -name nominal -simulator ngspice|hspice|spectre|xyce
              -cell_netlists {files}                  ;# .subckt per cell (CDL/SPICE)
              ?-command {ngspice -b -o %log %deck}?   ;# %deck %log %dir substituted
              ?-options {{.option ...}}? ?-step 0.001? ?-time_limit 600?
              ?-pushout 0.1? ?-glitch_threshold 0.1? ?-resolution 0.0005?]
create_sta_spice_model  -setup $setup -file models.lib -section tt   ;# .lib + section, or .include
create_sta_spice_corner -setup $setup -corner sta_corner:ss -section ss -temperature 125
create_sta_spice_supply -setup $setup -supply VDD -node vdd          ;# optional
create_sta_spice_pin_map -setup $setup -cell CELL -pin A -spice_pin a ;# exceptions only
```

  Times are in the session's user units (ns). Without `-command`, ngspice and Xyce have
  one; HSPICE and Spectre need one, since sites wrap them. Measurements use the
  library's thresholds always: nothing says yet what others a user would want.
- **Subckt reader:** port order of each `.subckt CELL p1 p2 …` (with `+` continuation),
  matched to Liberty pins and pg_pins by name, case-insensitively.
  `StaSpicePinMap` objects handle exceptions. Body and well pins (Liberty
  `pg_type nwell/pwell`) go to their supply nets. A library without pg_pins (IHP
  SG13G2) has its cells' supply ports from the `StaSpiceSupply` objects.
- **Dialects:** the deck is written in HSPICE-compatible SPICE (`.include`, `.lib`,
  `.param`, `.temp`, `.option`, `.tran`, `.meas tran ... TRIG ... VAL= RISE= TARG ...`,
  PWL sources). ngspice and Xyce read it directly, but for the temperature, which Xyce
  reads from `.options device temp=` alone (§9.11). Spectre gets `simulator lang=spice` at the
  top. Measurement parsers per simulator: ngspice log `name = value`, HSPICE/Xyce `.mt0`,
  Spectre `.measure` output. Commercial-simulator validation is RES-07.

#### 5.16.2 What is measured

| Quantity | Deck type | Measured | STA value compared |
|---|---|---|---|
| Stage delay and output slew | stage | input threshold → each load's threshold; slews at the library thresholds | cell + net arc delays and slews of that stage |
| Path data arrival | path | launch clock pin edge → each path pin | arrivals along the path (relative to the launch clock pin) |
| Clock network arrivals | path | clock source → launch and capture clock pins | clock arrival times |
| Setup/hold, recovery/removal | constraint | bisection on the data (or async) edge vs the capture clock edge | library constraint value at the path's slews |
| Path slack | path + constraint | recomposed: capture edge + capture clock arrival − constraint − data arrival | STA slack in "correlation view" |
| Clock gating setup/hold | constraint | as setup/hold on the gating cell's enable | gating check value |
| SI delta delay | SI | victim delay with aggressors aligned − without | Delta column |
| Glitch | SI | peak and width at victim receivers, victim held | `sta_glitches` height and width |
| Arc (library check) | arc | a single cell at Liberty index points | the Liberty table value (finds library vs model mismatches) |

**Correlation view.** The STA values compared are nominal: derates, uncertainty, POCV,
SI (except in SI decks) and CRPR adjustments are removed, while the full values are
reported beside them. Stage decks drive the stage input with a PWL ramp of STA's
canonical slew (or the library's `normalized_driver_waveform` when present), so
delay-calc error is separated from upstream slew error.

Each deck's STA values are worked out again along its own cells from its first slew, so
in a path deck, too, a slew comes from the cell before and not from the worst of all
inputs. A deck has no receiver model but the cells themselves.

#### 5.16.3 Deck contents (STA-082)

- Header comments: path id, scenario, STA values expected (also in `manifest.tcl`).
- Models (`.lib`/`.include`), `.temp` from the corner, `.param` for each supply voltage
  from the scenario (§5.11), voltage sources per supply net, cell netlist includes.
- Each path cell as an `X` instance with ports in subckt order. Side inputs are tied to
  their sensitizing values (§5.16.4) through the supply of their domain.
- Each path net's RC network from the store (node names `<net>_<n>`; coupling caps
  grounded unless SI deck). Side loads: other receivers on the net are instantiated as
  real cells with their outputs loaded by their pin caps (`-side_loads cells`, the
  default) or as their pin caps (`-side_loads caps`).
- Stimulus:
  - One source drives the deck's first pin: a port, a register's clock pin, or with
    `-clock_tree simulate` the clock's source. Its measured edge starts with STA's slew
    there, as the library's driver waveform for that pin, stretched to the slew, or a
    ramp. Times count from this pin, not from the clock's edge.
  - What a cell needs first (§5.16.4) is done before it, one change at a time: a pulse of
    the source to store the opposite value, and the cells' other inputs by sources of
    their own. All of a path's cells must be made ready by the one source; going through
    the changes with the cells' logic shows whether they are (`STA-SPC-011` if not, as
    for a register clocked by a divider).
  - The capturing clock's way is a deck of its own (type `clock`).
- Changes are far enough apart for everything to settle: twice the deck's delay and four
  times its slowest slew.
- Supplies: with power intent, the design's supply that the pg_pin is on, at the scenario's
  voltage for early or late analysis (0 V for one that the power state has off): one source
  for each, also where two have the same voltage. A pin whose supply or its voltage isn't
  known has the corner's `StaSupplyVoltage` by the pg_pin's `voltage_name` or name; else
  the corner's voltage, for what has the library's nominal voltage; else the library's
  (`STA-SPC-013` when none has it). A three-state output starts at the opposite level
  through 1 MΩ; one that is switched off has nothing to measure.
- `.tran` step from the setup and stop from the path length; one `.meas` per measured quantity, named
  `d_<point>`, `s_<point>`, `a_<point>`: the delay from the point before (in a stage from
  its input), the slew between the library's thresholds, and the arrival from the first
  pin. A stage's point 0 is the cell's output and its others are the net's loads.
- A path that has a cell that can't switch, or without a netlist, has the reason in the
  manifest (`-error`) in place of the deck; the others are made.

#### 5.16.4 Arc sensitization (STA-081)

- For each cell on the path and the arc used (from pin, to pin, both edges, the `when`
  STA used), find the input values, and for a cell that stores something the changes
  before the measured one, that make the output switch: consistent with the `when`, the
  arc's sense and the scenario's case constants.
- One search does it for all cells: breadth first over the inputs that matter × what is
  stored, one pin changing at a time, so nothing races and the way found is the
  shortest. Up to 20 inputs that matter (2²⁰ values). A cell without storage needs
  no way there, so there it is the truth table.
- Of equally short ways to a delay, the one that leaves the fewest transistors in
  parallel: as many other inputs as possible that would each switch the output back.
  Libraries give the slowest delay for an arc that doesn't say, so any other choice
  compares it with a faster one.
- An arc without a `when` prefers values for which every `when` of the same pins' other
  arcs is false: it stands for what they leave.
- Pins that don't matter are 0, or their constant; retention pins are as in normal use
  (`retention_pin`'s value).
- Sequential cells: the clock, data, clear, preset and enable changes that store the
  opposite value first. Functions, `ff`, `latch`, `statetable`, `three_state` and inout
  pins are modelled; `enable_also` isn't.
- Checks: the last two changes are the pair, in the order that meets the check, and the
  output watched is one that ends otherwise in the wrong order. Setup and recovery prefer
  one that switches (a late one is delayed), hold and removal one that stays (a short one
  shows as a glitch).
- No values do it: the path is marked "not sensitizable in SPICE" (a false-path
  candidate) and skipped, with a reason (`STA-SPC-010`).

#### 5.16.5 Constraint decks (STA-083)

- The register in place, for setup, hold, recovery, removal and clock gating cells'
  checks: the last cell of the data path with its RC drives the pin, and the clock comes
  as a ramp at the clock pin with STA's slew, or with `-clock_tree simulate` through its
  cells. What is simulated starts no further back than the output of a cell that doesn't
  just follow its input, as a register; a clock gate that is on does. Also a library
  cell's check on its own, at any slews and load, for STA-086. Checks without a library
  arc (`set_data_check`, `set_clock_gating_check` on plain gates) have no deck.
- The deck's `.param sta_margin` is how long the edge that should be first comes before
  the other, by STA's nominal delays from the sources to the pins. The time between the
  two edges at the pins is measured (`t_pair`), and that is the result.
- **Pass or fail** (as cells are characterized): the output ends at the right level,
  within 10 % of its swing; and where it switches, its delay is at most `pushout` (10 %)
  more than with a large margin; where it stays, it moves by at most `glitch_threshold`
  (10 %) of its swing. Which of the two follows from the output, not from the type of
  the check. The setup object has both limits, since libraries differ (RES-09).
- **Bisection** between a large margin on either side, from the cell's own delays and
  slews, to `resolution` (0.5 ps; about 12 simulations), run by STA's runner: each try
  has its own deck with its own `sta_margin`. A cell that fails at the large margin, or
  passes on the wrong side, has no limit (`STA-SPC-015`). A simulator's own bisection
  isn't used.
- Result: the time found, the library's value at STA's slews without its derate, and the
  path's slack with the one in place of the other.
- The manifest has type `constraint`, the measure `t_pair` of kind `margin`, and
  `-search` with the ends of the search and what passes.

#### 5.16.6 SI decks (STA-124)

- **Delta delay** (`-type crosstalk`, `p<path>_x<stage>.sp`): the victim stage twice in one
  deck, with its full RC. In one copy every coupling goes to ground; in the other those of the
  aggressors STA counts go to a source each. Measured: the quiet delay, the time from the quiet to
  the disturbed crossing at the load (the last crossing late, the first early, as in §5.10.3), and the
  disturbed slew.
- **Glitch** (`-glitches`, `g<n>.sp`): the victim's driver switched to the level by its weakest arc
  (the largest `driver_resistance`), then, once that has settled, the aggressors. This holds
  registers too, which have no input to tie. A deck is of one stored glitch: its receiver, region and
  alignment. Measured: the peak from the rail, and the width at half of it, which takes a
  second simulation, since simulators' `.meas` differ in whether a level may be a result.
- An aggressor is an ideal ramp through its supply at STA's slew and alignment (`Delta::starts`,
  `CombinedGlitch::starts`), not its driver and its RC. That is what STA assumes, so that a
  difference is in the victim: its driver's resistance, its network and how pulses add up.
  STA's alignment is from the start of the ramp that stands for the victim driver's output, so an error of
  the cell's delay also moves the noise. Not aligned anew by simulation.
- STA's glitch values are for the library's voltages; at a corner with others the deck has the corner's.
- **Measured** on SKY130 (`sky130_crosstalk_test.tcl`, nightly): five wires of 300 µm beside each other
  with drivers from `inv_1` to `inv_4`, two thirds of their capacitance coupling. STA less SPICE:

  | | Values | Mean | Largest |
  |---|---|---|---|
  | later by crosstalk | 12 | 5 % | 48 % |
  | earlier by crosstalk (more negative) | 12 | 19 % | 60 % |
  | transition times with it | 24 | 0 % | 23 % |
  | glitch heights | 19 | 21 % | 53 % |
  | glitch widths | 19 | 6 % | 32 % |

  With at most 27 % coupling the delays' means are 21 % late and 24 % early. The largest errors are of small
  values: 38 ps against 25. The decks have STA's alignment; moving the neighbours in SPICE to the worst times
  makes a net with a weak pull-up and two thirds coupling 25 to 33 % later than STA has it, and no other
  net notably later. Glitches are at most 5 % too low, also with slow inputs.

#### 5.16.7 Runner and report (STA-084)

- `sta_write_spice_decks -setup s ?-paths $p? ?-glitches $g? -dir d ?-type stage|path|clock|constraint|crosstalk|all?
  ?-side_loads cells|capacitances? ?-with_clocks?` writes decks for path objects (typically
  `[get_sta_paths -filter {.slack < 0}]` after `sta_run`), `manifest.tcl` (one
  `sta_spice_deck` command per deck: the deck, its path's scenario, startpoint, endpoint and
  edges, the quantities, the STA values and how to search for a margin) and `run_all.sh`.
  Stale paths are refused: decks must match current timing. A stored path is put back on the
  graph by its pins and transitions (`results/live_path.hpp`). `-glitches` takes stored glitches (§5.16.6).
- `sta_run_spice_correlation -dir d ?-jobs n?` runs the simulator (at most
  `max_concurrency` processes at once, with a timeout each), parses measurements, does
  bisections, and writes `results.tcl` (one `sta_spice_result` command per measured
  quantity: the deck, the quantity, the SPICE and STA values, and a message when it failed).
  It also makes a `StaCorrelationRun` with one `StaCorrelationResult` per measured quantity
  (§3.5.2), so results can be filtered
  (`get_sta_correlation_results -filter {.relative_error > 0.05}`) and followed to their
  paths (`.path.steps`). `sta_read_spice_correlation -dir d` re-creates the objects from a
  directory's `manifest.tcl` and `results.tcl` in a new session, matching each deck to the
  newest stored path with its scenario, check, startpoint, endpoint, edges and slack.
- The two files are Tcl commands, but STA parses them and never evaluates them, so a
  directory from someone else can't run anything; `sta_spice_deck` and `sta_spice_result`
  aren't commands of the shell. A deck's name must be a file beside the manifest.
- `sta_show_spice_correlation -dir d ?-csv f?` prints, per quantity: count, mean error,
  standard deviation, max error (absolute and %), and the 10 worst outliers with their
  decks. It flags results off by more than `-tolerance` (5 %) and `-time_tolerance` (5 ps)
  both; a margin has the time only (RES-09).
- Failure handling: simulator not found, convergence failure, or a missing measurement
  is reported per deck; the rest continue.

#### 5.16.8 CI correlation (STA-085)

- `tools/fetch_pdk.sh` (§7.3a) fetches SKY130 `sky130_fd_sc_hd` Liberty and the
  `sky130_fd_pr` models into `STA_PDK_DIR`; the same script fetches GF180MCU and IHP
  SG13G2. The PDK's cell netlists have no wire or junction capacitance, which made ngspice
  25 to 32 % faster than the library at small loads. So `fetch_pdk.sh sky130-extracted`
  builds Magic at a fixed commit and extracts every cell from its layout, with the
  capacitances; wire resistance inside a cell is left out. It also writes a models file with
  only the devices that the cells have: the same results, 25 times faster.
- `tests/data/sky130`: a small structural Verilog design (register-to-register paths, a
  clock tree, inverters, NANDs, a mux, a latch, async-reset flops) with a hand-written SPEF.
- `tests/tcl/sky130_correlation_test.tcl` writes, runs and reads the decks of all its paths
  with the user's commands, and holds the errors to the limits in RES-09. It runs with
  `STA_SPICE=1` only.
- The CI job `spice`, nightly and on demand, runs it with the tests of the library's arcs,
  puts the errors on its summary page and every value into an artifact.

#### 5.16.9 Library check (STA-086)

A design-independent utility that characterises chosen library cells in SPICE and
compares the results with Liberty:

```
sta_run_spice_library_check -setup s -libraries libs ?-cells pattern?
    ?-voltages volts? ?-points corners|diagonal|all? ?-type {arc constraint}? ?-corner c?
    -dir d ?-jobs n?
```

- For each cell, arc and chosen index point (`corners`: the table's corner points;
  `diagonal`: corners plus the diagonal; `all`), it writes an arc deck (§5.16.2): the
  cell's subckt from the setup, a PWL ramp of the index slew at the library's slew
  thresholds, a lumped load of the index capacitance, side inputs sensitized
  (§5.16.4), supplies at the voltage, and `.temp` from the library's
  `nom_temperature`. Constraints use the bisection of §5.16.5.
- **At a library's own voltage**, results are compared with that library's tables: a
  check of the library against the SPICE models.
- The device models' section is that of the `StaSpiceCorner` of `-corner`, else of the
  corners with the library, which must agree. An arc's deck is one measurement of its delay
  and slew, so `-type` chooses between arcs and checks, as in `sta_write_spice_decks`.
- **At other voltages** (`-voltages`, inside the libraries' range; made with STA-134), results are
  compared with interpolation between the bracketing libraries, by both methods, and
  the run makes a `StaVoltageModel` with `source spice` (§5.11.6). The points are those of the
  lower library's tables; the results keep the logarithm's value (a line's for constraints).
- Results are a `StaCorrelationRun` with one `StaCorrelationResult` per quantity
  (`quantity` `DELAY`, `SLEW` or `MARGIN`, with `library_name`, `cell_name`, `condition`,
  `input_slew`, `related_slew` and `load` instead of a path), reported by
  `sta_show_spice_correlation`, by cell too. Runs use the runner of §5.16.7, at most
  `max_concurrency` simulator processes at once.

---

## 6. Layout Engine features required

These go in `SynthoSilicon/layout_engine` as issues, each with an LE PR and a release
(0.3.2) that STA then pins in `le_project.toml`/`le_project.lock`.

**Status (December 2026):** LE-1…LE-10 are merged on Layout Engine's `main`
(layout_engine #416–#425). They aren't released yet, so STA-006 pins that commit
(`rev` with `allow_unsigned`, §8), and the interims below are not needed: each STA issue
uses the LE feature directly. LE-11 (#438) and the `.led` fix for unit-typed fields
(#451) are merged too; STA-006 pins 90161d0. LE-12 (#454) is merged as well; STA-011
pins 72a6d86. STA-040 pins 69ad3d7, with field defaults in creates (#463), root-level
current objects (#464), unset optional fields read and cleared as `{}` (#468, #470)
and bare bool filters (#456). LE-13 (#481), LE-14 (#490) and LE-15 (#493, #499) are
merged too, and the pin is now d5abdd6; STA-023, STA-042 and the computed properties
(§3.5) can use them.

LE-4, LE-6, LE-7, LE-8 and LE-10 shape every STA class, its tokens and its units, so
STA-006 (and with it every issue that adds a class) waits for them rather than building
a workaround that each class and test would later have to undo. The other five have
small, local interims, listed below.

| Id | Feature | Why | Interim |
|---|---|---|---|
| LE-1 | **SDK: oneTBB headers and a `le::tbb` CMake target** (prebuilt SDK installs the oneTBB headers matching the bundled `libtbb.so.12`; the source build aliases `le::tbb` to `TBB::tbb`); document in `EXTENSION_SDK.md` that extension parallelism through TBB is capped by `max_concurrency` | R7: parallelism that obeys LE's process-wide cap, as a supported target in both kinds of build (STA now builds LE from source, where TBB is found but not offered to extensions) | STA's `std::jthread` backend (§4.3) |
| LE-2 | **`ExtensionContext::other(std::string_view extension)`** (and on `ExtGuiContext`): a context on the same session for another extension's name, so one extension's code can reach another's `data<T>()` | R5: other extensions call `sta::Timing::of(ctx)` from listeners, GUI callbacks and Tcl commands | `Timing::of(LeHandle*)` from `tcl_session()` and tests only |
| LE-3 | **Extensions can use a dependency's C++ API:** `le_add_extension` links each `[dependencies]` extension's `<dep>_core` (include dirs + library); document it in `EXTENSION_SDK.md`; cover it in the SDK smoke test with two template extensions | R5: supported include/link path for `#include <sta/timing.hpp>` | A consumer adds `LINK sta_core` by hand (works but unsupported) |
| LE-4 | **Occurrence identity and reference lists.** (a) A token below the current schematic keeps the instance path it was reached by: `get_instances u_mid2/u_leaf` returns `instance:u_mid2/u_leaf`, `get_instances **` lists every occurrence, and a reference read from an occurrence (`.net` of a pin) is named in the same occurrence. Stored properties are still the shared definition's. (b) An `occurrence=True` option on reference fields of extension classes, stored as (instance path, id), shown and resolved as occurrence tokens, followed by `get_properties` paths and `-of`. (c) `is_list=True` reference fields (plain and occurrence) to pool classes, with tokens, `-of` and chained paths. (d) `.full_name` on netlist objects | Timing is per occurrence (§2 fact 14); path points, constraints and parasitics name occurrence pins and nets; SDC object lists need reference lists | None: STA-006 waits for it (§10.2) |
| LE-5 | **Computed properties from extensions.** `Registry::add_property(class, name, type, unit, description, getter)` where `getter(const ReadView&, id, occurrence path) → value`; shown by `get_properties`, `report_properties`, the Properties panel, CSV export and usable in `-filter` and sorting; names on another owner's classes must start with the extension's prefix; documented cost model (evaluated per read) | Values that change every update (arrival, slack, slew, load) visible as properties without storing them (§3.5.3) | Per-pin and per-net values only in reports and the C++ API; snapshot objects (summaries, paths, violations) don't need computed properties |
| LE-6 | **Session-managed and read-only classes.** Class options: `undoable=False` (create/update/delete validated and reported to listeners, never recorded for undo; refused as a child of an undoable or core class); `tcl_create`/`tcl_update`/`tcl_delete` switches for the generated commands; field option `read_only=True` (no update flag); extension-supplied `create_check`/`update_check`/`delete_check` functions; batch create (`create_<type>_batch`, one listener notification, one change-log entry per object kind) | Imported libraries and results must not enter undo history or be edited by hand; constraints need STA's validation; materializing 50 000 path points or 2 M library objects must be fast (§3.5.1) | None: STA-006 waits for it (§10.2) |
| LE-7 | **Compact shared numeric arrays.** A list field option (`shared_array=True`) for `float`/`double`/`u32`/`dbu` storing an immutable, reference-counted array: copying an object or holding the array is free, an update replaces the array, an extension can hold a reference after its view closes; `get_properties` shows a list (`report_properties` truncates long ones) | Liberty tables and RC networks live once in memory, shared by the database and the engine's compiled cache (§3.3), and the engine propagates without holding an LE lock | None: STA-006 waits for it (§10.2) |
| LE-8 | **Parent-scoped name tokens for any class.** A `unique_per_parent` name gives `type:PARENT/NAME` (like `design:LIB/NAME`) under any named parent, and an extension class can declare `has_current_access`, which generates `current_<type>` and makes `type:NAME` resolve within the current parent | `sta_clock:func/CLK`, `liberty_cell:slow/NAND2_X1` instead of numeric tokens (§2 fact 17); `current_sta_scenario` and `current_sta_mode` | None: STA-006 waits for it (§10.2) |
| LE-9 | **Core parasitic classes** `RcCorner` and `NetParasitics` (§5.6.1), session-only for now, with `docs/PARASITICS.md` describing the contract | One neutral place for extraction results that STA, the extraction extension and later IR/EM tools share, with no dependency between them (R8) | STA defines `StaRcCorner`/`StaNetParasitics` with the same fields, and the extractor depends on `sta` |
| LE-10 | **Physical unit field types.** `time`, `capacitance`, `resistance`, `voltage`, `current`, `power`, `frequency` field types stored as SI `double`; `get_properties`, `report_properties`, `-filter`, generated update flags and the Properties panel use per-session user units, set through the SDK (`ReadView::units()` extension) and shown by `report_units` | `.slack` reads in ns and `-filter {.slack < -0.05}` means ns, not seconds (§3.5.1) | None: STA-006 waits for it (§10.2) |
| LE-11 | **Saved occurrence references and reference lists** (layout_engine #438): `.led` files store `occurrence=True` reference fields and reference lists, so persistent classes may have them | Constraints are saved inputs (§4.4) and name occurrence pins and object lists | None: merged |
| LE-12 | **Property paths through lists** (layout_engine #454): a field after list hops reads on every object reached (`.arcs.tables.values`, `.points.arrival`), list fields may end a path, and doubles print at full precision | Users script over libraries and timing results with `get_properties` paths (§3.5) | None: merged |
| LE-13 | **Flat connectivity** (layout_engine #481): a cached, immutable snapshot of a top Design's connectivity across hierarchy. It holds leaf occurrences (the caller says which Designs are leaves), merged nets with a canonical occurrence, aliases and leaf pins, the Placement of each leaf, and dense indices both ways. Tcl gets leaf-pin and all-connected queries | One definition of a net across hierarchy for STA, extractors (`NetParasitics` names the canonical occurrence), routing, power and the GUI (§3.6) | STA-020's own flattening, which STA-023 replaced |
| LE-14 | **SPEF reader and writer** (layout_engine #490): `read_spef`/`write_spef` for `RcCorner`/`NetParasitics`, as §5.6.3 describes. Parsed in parallel, all-or-nothing with `file:line` errors, objects replaced in place and couplings set after, one undo step, write → read identity | SPEF is the file form of core classes; timing, IR drop, EM, the GUI and extractors all need it (§5.6.3) | None: STA reads `NetParasitics`, made by an extractor or tests, until then |
| LE-15 | **Computed properties reach extension data** (layout_engine #493): a computed property's getter gets its extension's `ExtensionContext` (or a way to make one from the view), so it can read `data<T>()` | Every STA computed property (§3.5: `.sta_rc_source`, slacks, slews, capacitances) reads the engine's cached results | None for timing; the properties are registered when it lands |

LE-4 to LE-10 are written as LE features, not STA ones: each comes with LE's own
generated tests, docs in `EXTENSION_SDK.md`, a use in the `full` extension template
where it fits, and, wherever extension authors use it, new instructions in the agent
guide `examples/templates/AGENTS.md.in` (which `le` writes into every extension's
`AGENTS.md`). They are ordered by need: LE-6, LE-4, LE-7, LE-10 and LE-8 first
(STA-006 waits for them), then LE-1 (small, any time), LE-9 (parasitics, needed from
STA-041), LE-5 (computed properties, needed from STA-073), and LE-2 and LE-3 (needed
from STA-100's consumer test).

Not needed, noted for later: field-level change info in `ChangeLogEntry` (STA diffs its
compiled form instead), building a Schematic from DEF connectivity for DEF-only flows,
a public placement-transform helper (STA implements the orientation transform itself),
and drawing timing paths in the layout view (a later GUI issue: an overlay that draws
selected `StaPath`s).

---

## 7. Test data

### 7.1 Synthetic libraries (STA-005, extended by later issues)

`tests/gen/gen_liberty.py` (deterministic, no dependencies) writes small Liberty files
with closed-form tables, so tests can compute expected values exactly:

- `delay = a + b·S_in + c·C_load`, `slew = d + e·S_in + f·C_load`, chosen per cell and
  arc.
- Cells: INV, BUF, NAND2, NOR2, AOI21, MUX2, XOR2, TBUF (three-state), CKBUF, DFF
  (setup/hold), DFFR (async reset, recovery/removal), LATCH, ICG, a tie cell, a level
  shifter (LH), an isolation cell, an always-on buffer.
- Variants:
  - NLDM only;
  - + CCS (current waveforms consistent with the NLDM tables for lumped loads);
  - + LVF (σ = k·delay, with mean shift and skewness);
  - + Liberty AOCV tables;
  - + CCSN and noise immunity;
  - libraries at 0.9 V and 0.72 V, and slow/fast corners;
  - thresholds 50/50 with slews 20–80 and 30–70 (to test conversions).

The generated files are committed (small), so tests don't run Python.

### 7.2 Designs (committed)

Hand-written structural Verilog: `chain` (inverter chain), `reg2reg` (two flops and
logic), `multiclock` (two clocks, a generated divide-by-2, a mux), `latchy` (latch
pipeline with borrowing), `gated` (ICG and inferred gating), `tristate`, `hier`
(two-level hierarchy, a module instantiated twice), `mv` (two domains with LS and ISO),
`loop` (a combinational loop). Each comes with SDC, SPEF (with coupling for SI tests),
UPF where relevant, and expected values computed in the tests.

### 7.3 Benchmarks (local, not committed)

`STA_BENCH_DATA` points at a directory with the ISPD22 benchmarks (Nangate45 CCS
libraries, `design_original.v`, `design.sdc`, DEF), LE's `hier/` design and the `aes_1M`
DEF. `tools/bench.py` writes a design of any size from AES_1, with RC, measures the list
of §4.8 on it with one processor and with 8 threads, and writes
`benchmark_results/*.json`; `--against` compares with an earlier one. It needs a Release
build's `le_shell`. Memory is measured in a run of its own, in which Layout Engine's
allocator gives freed memory back at once.

### 7.3a Open PDKs (fetched, not committed)

Three open PDKs, all Apache-2.0, provide real libraries and SPICE models.
`tools/fetch_pdk.sh sky130|sky130-extracted|gf180mcu|gf180mcu-extracted|ihp-sg13g2 ...` downloads them
into a cache directory, `STA_PDK_DIR`, one directory each with its source in `SOURCE`.
Tests that need one skip when it's absent.

SKY130 and GF180MCU come from builds of open_pdks, whose complete libraries need no
assembly here: the releases of `fossi-foundation/ciel-releases` for open_pdks f6eeac7
(SKY130) and 354ca96 (GF180MCU), checked by SHA-256. Each has the commits of its own
sources in `<variant>/.config/nodeinfo.json`. IHP SG13G2 comes from its repository at
commit e73adb4. ngspice 42 simulates the cells of the first two as they are; IHP's MOS
models are Verilog-A, which OpenVAF has to compile first.

| PDK | Standard cells | Liberty as shipped | SPICE | Useful for |
|---|---|---|---|---|
| SkyWater SKY130 (`google/skywater-pdk` and its `-libs-*` repos) | `sky130_fd_sc_hd` (and hs, ls, ms, lp, hdll) | per-cell `.lib.json` only: complete libraries come from the open_pdks build | `sky130_fd_pr` corners tt/ff/ss/sf/fs and more, **with MOS mismatch models**; per-cell `.spice` netlists | the main correlation PDK (§5.16.8); **CCS-noise libraries** (`ff_n40C_1v95_ccsnoise`, `ss_n40C_1v60_ccsnoise`); many voltages per corner (e.g. ss −40 °C at 1.28–1.76 V) |
| GlobalFoundries GF180MCU (`google/gf180mcu-pdk`) | `gf180mcu_fd_sc_mcu7t5v0`, `mcu9t5v0` | a library header plus per-cell `.lib` files: complete libraries come from the open_pdks build | `gf180mcu_fd_pr` corners (statistical MOS sections still to check) | 1.8, 3.3 and 5 V libraries; a second process for correlation |
| IHP SG13G2 (`IHP-GmbH/IHP-Open-PDK`) | `sg13g2_stdcell` | **complete NLDM libraries** (fast, slow, typ at 1.2 V and 1.5 V nominal) | ngspice models with corner, **statistical and mismatch** libraries | the quickest real Liberty input (no assembly); Monte-Carlo studies |

None ships LVF, CCS timing or AOCV data, so those stay covered by the synthetic
libraries (§7.1). How much some of SKY130's cells vary is in §9.8.

### 7.4 Reference comparison (optional)

`tools/compare_opensta.py` runs OpenSTA (if installed) as a separate program with the
same Liberty, Verilog, SDC and SPEF, dumps per-endpoint slacks from both, and reports
differences above a tolerance (default 2 % or 5 ps). Expected differences (Ceff method,
CRPR defaults) are documented, not hidden.

---

## 8. CI (STA-002)

GitHub Actions on Ubuntu 24.04 (GCC 13, as the SDK requires):

- **build-test** (every push and PR): install Layout Engine's source-build dependencies
  (`le doctor` lists them; at least cmake, ninja, swig, tcl-dev, libreadline-dev,
  zlib1g-dev, python3, ccache), install `le`, then `le install` and `le test sta`.
  Because STA has a schema, this builds Layout Engine from source: cache `.le/` and
  ccache's directory, keyed on `le_project.lock`.
- **Layout Engine version.** Until LE-1…LE-15 are released, `le_project.toml` pins
  `[layout_engine]` to a commit of LE's `main` (`rev = "<sha>"`, `allow_unsigned = true`,
  recorded in `le_project.lock`); an STA PR that needs a later LE feature moves the pin.
  Once LE 0.3.2 (or 0.4) ships them, pin the release again
  (`version = ">=0.3, <0.4"`).
- **sanitizers** (nightly and on demand): the C++ tests with the thread sanitizer and with
  the address sanitizer (Layout Engine's `LE_SANITIZER`), those with 2 and 8 threads among them.
- **spice** (nightly and on demand): ngspice from apt, cached SKY130 with its extracted
  cells (§5.16.8, §7.3a), `STA_SPICE=1`.
- **build-test** also adds `examples/slack_history` to the project, builds it and runs its test.

---

## 9. Research items

Each becomes a GitHub issue labelled `research`. Each says what is unknown, why it
matters, and what "done" means (a decision recorded in this plan plus follow-up issues).

| Id | Topic | Why we can't just implement it |
|---|---|---|
| RES-01 (done; findings in §9.1) | Verify vendor formats and tool semantics: exact SDC 2.1 option list (the published SDC specification), tool-defined SDC behaviours (driving-cell delay, `set_drive` slew, exception priorities across tools), Liberty AOCV (`ocv_derate`) and LVF attribute spellings (the published Liberty reference, which covers both). AOCV/POCV side files are out of scope (§5.9.2) unless a public description, or samples that may legally be shared, turn up; then propose a reader as a new issue. **Public sources only, per §0 "Sources for formats"**: no NDA- or licence-gated material, no copied spec text or examples; each source and its terms recorded | The formats are owned by vendors; some details are documented only in licence-gated material we may not use, so they have to be settled from public sources and user-shared samples |
| RES-02 (done; findings in §9.7) | CCSN-based glitch propagation through cells and functional noise failure | Needs CCSN-characterized libraries and a validated propagation algorithm. SKY130 ships two CCS-noise libraries with matching SPICE (§7.3a), so a study can start once STA-015 reads them |
| RES-03 (done; findings in §9.6) | Full CCS waveform propagation (non-ramp waveforms between stages) | Accuracy vs cost unknown; needs SPICE studies on advanced nodes |
| RES-04 (done; findings in §9.4) | Multi-input switching (MIS) delay effects | No standard Liberty model; vendor-specific approaches |
| RES-05 (done; findings in §9.2) | IR-drop-aware timing (per-instance voltage annotation) and the accuracy of voltage interpolation between libraries | Needs IR-drop data sources and SPICE validation across voltages. The voltage-interpolation half can start now: SKY130 has several libraries per corner at nearby voltages (§7.3a), so interpolating between two and comparing with a third needs only the Liberty parser |
| RES-06 (done; findings in §9.10) | Spatially correlated POCV (distance-based sigma correlation) | Liberty's `ocv_derate_distance_group` gives a per-cell distance derate of the delay and its σ (§5.9.3), but not correlation between cells; no public standard data format for that; needs foundry-style data |
| RES-07 (Xyce done; findings in §9.11) | Commercial simulator validation (HSPICE, Spectre, Xyce) of the deck dialect and measurement parsing | HSPICE and Spectre need licensed simulators (the user's site) |
| RES-08 (done; findings in §9.8) | Statistical correlation: Monte-Carlo SPICE vs POCV/LVF sigma | SKY130 and IHP SG13G2 ship mismatch and statistical models (§7.3a), but no LVF libraries: the study characterises σ for a few cells with ngspice Monte-Carlo and compares STA's POCV/LVF path σ with Monte-Carlo path σ |
| RES-09 (done; findings in §9.12) | Correlation acceptance tolerances and constraint criteria (pushout %, glitch %) per technology | Determined from first correlation runs (STA-085) and user libraries. First arc decks (STA-082, ngspice 42, every 14th or 6th arc of the `_1` cells, typical corner): median error of STA against SPICE at a large load 9 % (delay) and 3 % (slew) on SKY130, 7 % and 2 % on GF180MCU; at a small load 25 % to 32 % and 13 % to 15 %, STA nearly always the slower. Both PDKs' cell netlists have no wire capacitance and no junction areas, so STA-085 extracts SKY130's from the layouts. With those (every 14th arc of the `_1` cells, tt, ngspice 42): median error 4 % for delays and slews at both loads, mean under 1 %; 95 % of the delays within 16 %, the most 36 % (`mux4_1`). STA-085's design, all 32 paths: arrivals mean 4.0 % (0.5 % without the clock tree, where STA is 3 to 10 % slower), most 9.9 %; delays mean 1.4 %, most 28.6 % (13 ps); slews mean 0.4 %, most 19.9 %; setup, hold, recovery and removal within 49 ps. Limits in CI: mean 5 % for all three, most 15 % (arrivals), 35 % (delays) and 30 % (slews) where the error is over 5 ps, and 75 ps for constraints. The plan's 10 % for any stage isn't met by the library itself. At a slow corner (ss, 1.60 V, 100 °C, `ss_100C_1v60`) and a fast one (ff, 1.95 V, -40 °C, `ff_n40C_1v95`), models and library alike: median error of the arcs 4 to 6 % for delays and slews; the slow library's delays are 3 to 4 % shorter than SPICE's on average. The design's arrivals: mean 0.3 % (slow) and 5.8 % (fast), most 9.9 % and 12.3 %; its delays: mean -1.0 % and 2.6 %, most 23 % and 28 %; its slews: mean -2.0 % and 1.2 %, most 26 % and 19 %, where an error of a value under 40 ps is taken as a part of 40 ps (typical delays then have a mean of 2.2 %). Its constraints: within 123 ps (slow; the library's hold times are the longer ones, but its setup times up to 64 ps shorter than SPICE's) and 25 ps (fast). Limits there as at the typical corner, but 8 % for the mean of the fast arrivals, 35 % for the largest of the slow slews and 150 ps for the slow constraints. The typical library's `inv_1`, `nand2_1` and `dfxtp_1` on their own at the corners and diagonal of their tables (STA-086): delays off by up to 40 % and slews by 21 %, falling outputs slower than SPICE's at large loads and rising ones faster by up to 20 %, which cancel in the mean; constraints within 120 ps, the most for the hold time of data with a 1.5 ns ramp, where the library asks for more than SPICE. So the 75 ps of the design's paths aren't met at the ends of the constraint tables. Limits: mean 5 %, most 40 % (delays) and 30 % (slews), where an error of a delay is taken as a part of a fifth of the input's transition time when the delay is shorter; 150 ps. |
| RES-10 (done; findings in §9.9) | Advanced SI: path-specific windows in PBA, logical correlation of aggressors, statistical combination of small aggressors, SI on clock nets | Algorithms with accuracy/runtime trade-offs to evaluate against SPICE |
| RES-11 (done; findings in §9.5) | Glitch threshold defaults and noise immunity when libraries lack noise data | Needs SPICE studies on target libraries; the open PDKs' libraries (most without noise data) and models are the first targets (§7.3a) |
| RES-12 (done; findings in §9.3) | Scale: collection handles vs token lists for very large SDC queries; memory with LE's netlist (#401) on 5M+ instance designs | Needs measurements on large designs |

### 9.1 RES-01 findings (December 2026)

Sources: the Liberty 2020.09 suite and the SDC 2.2 application note (§12), read only;
nothing copied. Each finding is written into the section it affects:

- **SDC version.** SDC 2.2 (June 2024) replaces 2.1 as the target. It adds
  `set_clock_jitter`, `create_generated_clock -preinvert`, `set_load -rise/-fall`,
  `set_max_capacitance -clock_path/-data_path`, `set_max_delay`/`set_min_delay -probe`
  and `set_timing_derate` `-min_period`, `-min_pulse_width` and the AOCV/POCV options,
  and drops `set_min_porosity` (§5.4.5). `sdc_version` is a variable, not a command.
- **Objects.** SDC defines only five options on `get_*`; STA takes no others. `all_registers -slave_clock_pins` was missing. No pattern means `*`;
  allowed hierarchy separators; bus names; and implicit object lookup, whose order SDC
  leaves to tools (§5.4.3).
- **Semantics.** SDC defines none: the driving-cell and `set_drive` models, exception
  priority, and the meaning of the new 2.2 options are STA's documented choices, checked
  against OpenSTA as an external program (§5.4.5, §5.4.6, §5.7). `set_driving_cell` has
  no `-multiply_by` in SDC 2.2 (1.1 to 2.0 had it).
- **Liberty LVF.** Spellings confirmed; retain-arc tables added; `sigma_type` defaults
  to `early_and_late`; LVF tables use ordinary `lu_table_template`s (§5.1.5).
- **Moment-based LVF.** `ocv_skewness` is the cube root of the third central moment
  (time units). §5.9.4 had treated it as a dimensionless coefficient; corrected.
- **Liberty AOCV.** Confirmed `ocv_table_template`/`ocv_derate`/`ocv_derate_factors`
  with required `rf_type`, `derate_type`, `path_type`; library- or cell-level groups;
  `default_ocv_derate_group`. Found `ocv_arc_depth` (an arc's depth contribution),
  now used for path depth (§5.9.2), and `ocv_derate_distance_group`, a distance derate
  for LVF (§5.9.3; noted under RES-06).
- **Table variables.** `related_out_total_output_net_capacitance` added (§5.1.2).
- **Side files.** The Liberty guide maps its AOCV syntax to another tool's AOCV file
  keywords, but gives no grammar for that file, so §5.9.2's decision stands.


### 9.2 RES-05 findings: interpolating between voltages (December 2026)

**Method.** `tools/research/res05_voltage_interpolation.py` fetches 34 SKY130
`sky130_fd_sc_hd` cells (inverters, buffers and clock buffers at several drives, NAND/NOR,
AOI/OAI, XOR, muxes, adders, a tristate buffer, a delay cell, five flops and latches)
from the per-cell Liberty JSON at a pinned commit. It uses the two corners that have
several voltages: ss −40 °C (1.28, 1.35, 1.40, 1.44, 1.60, 1.76 V) and ff −40 °C (1.56,
1.65, 1.76, 1.95 V). For each inner voltage it predicts every table point from the
bracketing libraries and compares the prediction with the real library. That is about
9,600 delay and 9,600 slew points, 440 constraint points and 260 pin capacitances per
voltage. Delays and slews are compared relative to max(|real|, 10 ps); constraints in
ps.

**Results** (median / p95 error):

| Corner, target (bracket) | Delay, linear | Delay, log | Delay, quadratic | Constraint ≤ 1.5 ns slews, linear / log (ps) |
|---|---|---|---|---|
| ss −40 °C, 1.35 V (1.28–1.40) | 4.3 % / 8.4 % | 2.1 % / 3.5 % | 1.1 % / 2.2 % | 55 / 158, 26 / 91 |
| ss −40 °C, 1.40 V (1.35–1.44) | 1.9 % / 4.3 % | 1.0 % / 3.9 % | 1.0 % / 2.1 % | 16 / 51, 8 / 23 |
| ss −40 °C, 1.44 V (1.40–1.60) | 3.2 % / 5.9 % | 2.0 % / 3.2 % | 1.7 % / 3.7 % | 24 / 79, 14 / 45 |
| ss −40 °C, 1.60 V (1.44–1.76) | 10.5 % / 18.0 % | 5.7 % / 9.9 % | 6.2 % / 14.0 % | 47 / 136, 28 / 66 |
| ff −40 °C, 1.65 V (1.56–1.76) | 1.6 % / 3.1 % | 0.9 % / 2.1 % | 0.4 % / 1.0 % | 3 / 11, 2 / 9 |
| ff −40 °C, 1.76 V (1.65–1.95) | 2.5 % / 6.6 % | 1.5 % / 4.7 % | 0.7 % / 1.7 % | 5 / 20, 4 / 19 |

Slews behave like delays. Pin capacitances are within 1 % (median) by any method.

**Conclusions:**
- **Error grows with the bracket's width and towards low voltage.** At gaps of 0.1 V or
  less, log interpolation is within about 2 % (median) and 4 % (p95); at 0.32 V it
  reaches 6 % and 10 %.
- **Interpolated delays are too slow** at 87–99 % of points, by both linear and log
  methods, because delay is convex in V. That is safe for setup and unsafe for hold,
  hence measured early margins in §5.11.4.
- **Quadratic interpolation** through a third library is best when the third library is
  close, but unstable otherwise (maxima of 40–190 % in the ss rows). It isn't the
  default; it could become an option if users ask.
- **Constraint tables are noisy in voltage.** In the ss corner, 19–23 % of constraint
  points (mostly at 5–10 ns transitions) don't lie between their neighbours' values, so
  no voltage interpolation can match them. Errors of tens of ps on setup and hold at
  slow corners are the library's, not the method's. `sta_voltages` warns when
  constraints come from interpolated libraries.
- **Other PDKs.** GF180MCU's voltages (1.62/3.0/4.5 V and similar) are too far apart
  for this study, and IHP SG13G2 has only two voltages per corner.

**Only SKY130.** The numbers above are for one 130 nm process at two corners; libraries
closer to threshold (low-voltage advanced nodes) should interpolate worse, others
better. Delay's convexity in V (and in log V) above threshold makes "errs slow" likely
to hold generally, but not its size. So STA ships no default margins or gap limits:
interpolation needs a voltage model measured on the user's libraries (§5.11.6), by the
leave-one-out check above or by SPICE (STA-086), which also gives the second process
(IHP SG13G2).

**In STA (STA-134).** `sta_analyze_voltage_scaling` gives the figures above for delays, slews and
constraints exactly (`sky130_voltage_test.tcl`). Against SPICE between two libraries the errors are
the libraries' own too: five cells between ss 1.40 and 1.60 V are off by 10 % / 23 % with SKY130's
public models, but by 2 % / 3 % against the 1.44 V library, since that library is itself up to 37 % off
those models. A model from SPICE is for models that the libraries were made with.

#### Cells with a supply of their own (IR drop, December 2026)

**Method.** `tools/research/res05_supply_drop.py` simulates extracted SKY130 cells with ngspice at three corners: typical 1.80 V, fast 1.95 V,
slow 1.28 V (the last near the thresholds). The estimates come from the same circuits at constant supplies, so no library's error is in them.

*Chains:* ten gates, each with its own drop of 0 to 10 % of the supply, on the supply alone or shared with a bounce of the ground; 288 cases a corner.
Error of the time through nine of them, mean and 95 % within, in %:

| What is taken | Typical | Fast | Slow |
|---|---|---|---|
| No drop | -12, 19 | -9, 15 | -40, 55 |
| Every cell at the lowest, 10 % down | +15, 22 | +12, 20 | +77, 138 |
| Every cell at the chain's average | 0, 6 | 0, 5 | +1, 24 |
| Each its own, between libraries 10 % apart | 0, 6 | +1, 5 | +6, 22 |
| and where the driver's swing crosses its threshold | +1, 3 | +1, 2 | +6, 20 |
| and libraries 5 % apart | 0, 3 | 0, 2 | +2, 18 |
| and half of the driver's level in the cell's voltage | 0, 2 | 0, 2 | +1, 11 |

*Dips:* one gate whose supply dips by a triangle of 0.5 to 10 times its switching. Error of its delay with a constant supply, 95 % within, in %:

| Constant supply | Typical, 10 % deep | 20 % deep | Slow, 10 % deep |
|---|---|---|---|
| Lowest value | 38 (too slow) | 110 | 165 |
| Average from its input's start to its output's end | 6 | 13 | 20 |
| Average over ten times that | 18 (too fast) | 36 | 42 |
| No drop | 25 | 47 | 55 |

**Conclusions:**
- **Each cell at its own voltage works.** With what multi-voltage timing has already, interpolation (§5.11.4) and the crossing on the driver's
  swing, a path is within 3 % at normal voltages, where one voltage for all is off by 15 to 22 %.
- **A gate's own supply isn't all of its voltage.** What turns its transistors on is its driver's high level against its own ground, or its own supply
  against its driver's low level. Half of that and half of its own supply (a quarter and three quarters in a gate of two stages) takes away up to half of what error is left. The
  half was chosen on these chains; it was the best or near it at each corner. It may serve cells between two voltages too, which wasn't looked at.
- **Near the thresholds it stays rough:** with 10 % less supply the delay is three times as long there.
- **A drop that changes with time** has to come as each cell's average while it switches. The lowest value is far too slow and the average over a cycle too fast.
  At 20 % and near the thresholds no constant stands for it (errors of 2 and more times).
- **Where the voltages come from:** power-grid analysers write a voltage for each instance; OpenROAD's `analyze_power_grid` does with `-voltage_file`. That
  one has no time in it. STA needs for each cell and corner a supply and a ground.
- **Cost:** a cell with its own voltage has its own interpolated tables. Voltages in steps of a few millivolts let cells share them.

Building it is issue 268. Not checked: other processes, wires between the gates, constraints of registers, a whole routed design with a real grid.

---

### 9.3 RES-12 findings: designs of millions of cells (December 2026)

Measured on copies of ISPD22's AES_1 with Nangate45 cells, one scenario, 8 threads, on a
machine with 43 GB. Growth of the process, in GB:

| | 1.0M cells | 2.5M cells | 5.0M cells |
|---|---|---|---|
| Layout Engine's netlist | 2.1 | 4.6 | 9.1 |
| Parasitics as read (SPEF) | 1.9 | 4.7 | not measured |
| STA's linked netlist | 0.7 | 1.7 | 3.9 |
| Timing in full | 3.4 | 8.5 | not measured |
| Together | 8.1 | 19.5 | about 39, by the others |
| *Peak while the Verilog is read* | *4.1* | *10.1* | *20.1* |
| *Time to read the Verilog* | *13 s* | *34 s* | *71 s* |

- **Memory grows with the cells and no faster.** A design costs about 8 GB for each million
  cells, half of it STA's. Five million with RC don't fit this machine beside its other
  work, so they weren't timed; their netlist was linked, in 12 s.
- **Reading the Verilog isn't the limit**: its peak is half of what the design takes later.
  It is for a netlist that doesn't declare its wires, which Verilog allows: 8.8 GB for each
  million cells (layout_engine #565). `tools/bench.py` wrote one so until this
  measurement, so its earlier `read_verilog_s` and `peak_mb` don't compare with later ones.
- **STA's own part** stays within its target for each million cells (§4.8), so nothing is
  changed here. What takes it is listed there.

**SDC collections stay Tcl lists of tokens.** At five million cells:

| Query | Time | Memory it left |
|---|---|---|
| `get_cells *` | 4.1 s | 0.75 GB |
| `get_nets *` | 5.3 s | 0.1 GB |
| `get_pins */*` | 16.0 s | 2.2 GB |
| `all_registers` | 0.7 s | none |
| `set_false_path -to [get_pins */D]` | 8.1 s | 0.2 GB |

(Part of the memory is what the query before had freed.) A handle to a collection would
save most of it, but Tcl's list commands and Layout Engine's own commands, `get_properties`
among them, couldn't take one, so every script would need commands of its own for it. A
constraint file names all pins of a design rarely, and seconds are little beside reading
such a design. What made real files slow was many commands of one object each: 16,000
exceptions took 57 s at a million cells, and 6.6 s now (issue 234). If a user's constraints do spend their time in
large queries, the first thing to try is to let an SDC command take what a query nested in
it found, without making the tokens: that changes no script. Work that needs fast answers, such as an
optimizer's, uses the C++ API (§5.14), not Tcl.

### 9.4 RES-04 findings: several inputs switching together (December 2026)

A library's arc is measured with one input switching. When two switch at nearly the same
time a gate is faster or slower than that, and Liberty has nothing to say so. Measured on twelve
SKY130 cells with ngspice (`tools/research/res04_multi_input.py`), at a typical, a fast (-40 °C, 1.95 V) and a
slow (-40 °C, 1.28 V) corner, three transition times and three loads; against the cell's
own delays with one input, so no library's error is in it.

- **Transistors in parallel** (a NAND's falling inputs, a NOR's rising ones): both together
  switch the output sooner than either alone, so STA's *early* arrival is too late and a
  hold slack too good.
- **Transistors in series** (a NAND's rising inputs, a NOR's falling ones): the output comes
  later than after the last input alone, so STA's *late* arrival is too early and a setup
  slack too good.

How far the output is from STA's time for it, for two inputs at once, in % of the gate's
delay (mean over cells and loads):

| | Typical | Fast | Slow |
|---|---|---|---|
| Parallel, quick inputs | -34 | -34 | -26 |
| Parallel, middle inputs | -28 | -33 | -16 |
| Series, quick inputs | 2 | 2 | 3 |
| Series, middle inputs | 5 | 10 | 5 |
| Series, slow inputs | 14 | 31 | 6 |

("Quick", "middle" and "slow" are 0.02, 0.1 and 0.3 ns from 20 to 80 %, twelve times that at the slow corner.)

- **The parallel case is the large one**: from -20 to -50 % for two inputs of a NAND or NOR
  at the typical corner, and to -70 % when all four of a cell switch. Its output transition is
  half as long too, which makes the next cell faster.
- **The series case is small but for slow inputs into light loads**, where it is up to 40 %
  at the typical corner, and there the delay itself is short.
- **It needs the inputs close together.** With middle and slow inputs half of it is gone when they are 0.2
  of the ramp (the transition time from 0 to 100 %) apart, and all of it at 0.5 to 1. With quick inputs the
  gate's own delay takes the place of the ramp.

**How often it may happen** (`tools/research/res04_multi_input.tcl`, the 1000 worst paths each of four
ISPD22 designs, no RC). It says how many of a path's cells are gates with another input
whose worst arrival is that close to the path's. Nothing checks that it switches in the same cycle
or the same way, so this is the most there can be:

| | Setup: cells of a path | within 0.1 ramp | within 0.3 | Hold: cells of a path | within 0.1 ramp | within 0.3 |
|---|---|---|---|---|---|---|
| AES_1 | 26 | 14 % | 28 % | 1 | 0 % | 1 % |
| openMSP430_1 | 18 | 2 % | 6 % | 4 | 8 % | 14 % |
| SPARX | 16 | 1 % | 9 % | 2 | 0 % | 46 % |
| Camellia | 30 | 4 % | 8 % | 3 | 19 % | 40 % |

The two tables multiplied, not simulated:

- **Setup** paths lose at most about one or two percent: few gates, a small part each.
- **Hold** paths are short, so one gate counts: 30 % of one cell's delay in a path of three is
  some 10 % of the path.

**What to do.** Nothing. John decided on 28 December 2026 that STA takes a library's characterization as
it is and adds no pessimism of its own, so there will be no factor for inputs that switch together
(issue 246, closed). Who wants to cover it can give the gates concerned an early derate
(`set_timing_derate -early -cell_delay`, "Timing derates" in `COMMANDS.md`).

### 9.5 RES-11 findings: glitch limits without noise data (December 2026)

How high a glitch must be to do harm at SKY130 cells, with ngspice
(`tools/research/res11_glitch_limits.py`): ten gates, two flops and a latch, triangular bumps on a low and on a
high input, six widths, at a typical, a fast (100 °C, 1.95 V) and a slow (-40 °C, 1.28 V)
corner. "Passed on" is when a gate's output moves by 0.3 of the supply, so that the next net has a
glitch of the limit's size; "changed" is when a flop or latch stores another value because of a bump on its clock
or reset. The least height for any of the cells, in parts of the supply, by the width at half the height:

| | 0.02 ns | 0.05 ns | 0.1 ns | 0.2 ns | 0.5 ns | 2 ns |
|---|---|---|---|---|---|---|
| Passed on, typical | 0.72 | 0.59 | 0.53 | 0.50 | 0.47 | 0.44 |
| Passed on, fast | 0.59 | 0.50 | 0.46 | 0.44 | 0.42 | 0.40 |
| Passed on, slow (widths × 12) | 0.79 | 0.73 | 0.70 | 0.67 | 0.63 | 0.58 |
| Changed, typical | none | none | 0.99 | 0.76 | 0.61 | 0.51 |
| Changed, fast | none | none | 0.81 | 0.64 | 0.54 | 0.49 |

- **The default of 0.3 stays.** At every corner and width it is below what any of the cells passes on, by at
  least a quarter, and a gate's output has then moved by less than a tenth. A technology with lower
  thresholds has less to spare, so it isn't raised for what SKY130 bears.
- **A low input is the weaker one**: 0.40 to 0.44 against 0.55 or more for a high one with wide glitches. One
  limit for both is therefore strict for `high_down`. That is this technology's p-channel
  transistors having the higher threshold, not a rule.
- **Narrow glitches do much less.** At 0.05 ns and the fast corner the strongest inverter needs 0.5 and the usual gates 0.64 to
  over 1. One limit for all widths reports many that do no harm, which only a library's
  `noise_immunity_*` tables, by width, can tell. Where those are missing and
  the list is too long, a higher `glitch_min_height` is right for a slow corner, and
  `sta_glitches -endpoints` shows where one is stored.
- **Clocks and resets** bear more than gates do, since the bump goes through an inverter or two in the
  cell first. They need no lower limit of their own.
- Not measured: glitches beyond the rails, bumps on both inputs at once, data inputs at the clock edge, and other
  technologies.

### 9.6 RES-03 findings: waveforms between stages (December 2026)

STA hands the next stage a time and a transition time, not the waveform. What that loses was measured with
ngspice (`tools/research/res03_waveforms.py`): three SKY130 drivers, six wires (0 to 15 kΩ, 5 to 120 fF), seven
receivers with their loads and both edges, at a typical, a fast (100 °C, 1.95 V) and a slow (-40 °C, 1.28 V) corner,
756 stages in all. The receiver got the real waveform, then simpler ones that pass half of the supply at the same
time. Its real waveform given again as points is within 0.1 % on average, which is the method's own error.

Error of the receiver's delay, in % of its input's transition time plus its delay (negative: too early), as the
mean, and what 95 % of the stages are within:

| Input | Typical | Fast | Slow |
|---|---|---|---|
| Ramp with the real 20 to 80 % time | -1.6, 6.6 | -0.7, 3.0 | -8.2, 23.7 |
| Ramp with the real 10 to 90 % time | -0.1, 3.6 | 0.1, 2.9 | -4.9, 18.0 |
| Ramp to the middle, then an exponential tail, with the real 20 to 80 % time | 0.7, 5.8 | 0.6, 4.4 | 1.1, 14.5 |
| Straight lines between the times of 11 levels | 0.2, 0.6 | 0.2, 0.5 | 0.4, 2.5 |

- **What is lost is the tail.** Behind a wire a waveform takes 1.6 to 2.7 times as long from 50 to 90 % as from 10 to
  50 %. A ramp has no tail, so the receiver switches too early and its output is too steep: 5 % on average at the
  typical corner, 19 % at the slow one. Both errors are optimistic for setup.
- **It depends on what the library was characterised with**, since STA looks its tables up by the transition time
  alone. With ramps it is the first row. With a shape that has a tail it is the third, whose mean is
  about 1 % and to the safe side for setup.
- **Short wires lose little.** Without wire resistance a ramp's delay is 3 ps off on average at the typical corner, and with 1 kΩ and
  40 fF 6 ps of 151. The worst stage is a small inverter with 20 fF behind 4 kΩ and 120 fF, at 64 ps.
- **The slow corner is worse for falling inputs**, five to fifteen times behind a wire: at 1.28 V the p-channel transistors
  conduct only at the end of the input's fall, so the delay is that of the tail. Its wires had twelve times the
  resistance, to be as slow beside the gates as at the other corners. Real wires don't slow down like that, so its
  results without wire resistance (-2 to -3 % for the ramp) and with the least (-11 %) are nearest to what a design has.
- **Eleven points are enough** to carry a waveform, at every corner.

**What to do.** Nothing in the delay calculation for now. Carrying the points is cheap: with CCS they are already known
at the far end of the wire. But nothing in a library says what a gate does with them, because its delay and current tables are both
by transition time. That takes a model of the gate which follows any input, and the one
Liberty has is the noise model's (`ccsn_first_stage` and its `dc_current`), which does follow a tail (§9.7). If that
model is built, waveforms can be carried with it, which is worth most at low supplies and behind long wires. Until then:

- keep long resistive nets buffered, for which transition limits help;
- at a low supply take some of the margin (`set_timing_derate`) for the tail if the library was characterised with ramps.

Not measured: whole paths, crosstalk on the waveform, and other technologies.

### 9.7 RES-02 findings: glitches through gates (December 2026)

SKY130's two libraries with CCS noise data (-40 °C, fast at 1.95 V and slow at 1.60 V) against ngspice
(`tools/research/res02_glitch_propagation.py`), for thirteen cells of one and two stages, three loads, triangular glitches of
0.3 to 1 of the supply, and transitions.

**The model.** Each stage has its current by input and output voltage (`dc_current`) and a Miller capacitance.
Its output voltage follows from

`(C_own + C_load + C_miller) · dV_out/dt = I(V_in, V_out) + C_miller · dV_in/dt`

`C_own`, the stage's own output capacitance, isn't in the library. It is fitted to the `output_voltage_*` waveforms, one for each edge: 1 to
20 fF here, and the waveforms are then met within 1 to 3 % of their length for most cells and 9 % for the worst (`nor4_1`,
whose inner nodes one capacitance can't stand for). A cell of two stages is two of these, one after the other.

| | Fast | Slow |
|---|---|---|
| Least input height that passes on 0.3 of the supply, model less SPICE: mean, 95 % within | 0.01, 0.07 | -0.01, 0.08 |
| Output height at the `propagated_noise` tables' own points, model less table | 0.00, 0.05 | 0.03, 0.10 |
| The same, table less SPICE | -0.01, 0.15 | 0.06, 0.37 |
| Height after four gates, waveform handed on | -0.03 to -0.01, 0.10 | -0.01 to 0.01, 0.02 |
| Height after four gates, height and width handed on as a triangle | -0.05, 0.36 | -0.04 to -0.01, 0.65 |

(In parts of the supply. Heights and widths of the tables are of a triangle, and the width is that of its foot, not at half its height.
The input transition times of `output_voltage_*` are the whole ramp's.)

- **The model is good enough to say what gets through.** Near the height where a gate starts to switch, a little more input
  makes much more output, so output heights there can be off by any amount; the input height at which that happens is right within 0.08.
- **What is left is mostly the libraries against these cells' SPICE**, which the tables show as well as
  the model does. Which netlist SKY130's cells were characterised with isn't known.
- **`propagated_noise` tables aren't for looking up.** They have seven glitches for a stage, at two
  loads. They are to check a model with, which is what they were used for here.
- **Hand on the waveform.** After four gates a triangle of the same height and width gives the wrong answer several
  times as often, since what a gate passes on isn't one.
- **Glitches die or grow.** After four gates nearly all have either gone or become a full transition, so
  following them to a flop gives a clear answer where a limit on the height at each gate doesn't.
- **Waveforms of transitions** (§9.6): the model's delays are 3 % too long at the fast corner and right at the slow one on average, but
  95 % are only within 10 to 14 %, so it can't replace the delay tables. It is off by the same with a tail as without, where a ramp in
  the tail's place is 5 % (fast) and 11 % (slow) too early. So it can tell what a waveform adds to a table's delay.

**What to do.** Glitch analysis keeps its limits, which need no such data. Following glitches to the endpoints with this
model, where the library has it, is `follow_glitches` (§5.10.4). There `C_own` isn't fitted but taken from the charge that the stage's
current brings during each `output_voltage_*` waveform, over how far that takes the output:
`(∫ I dt + C_miller · ΔV_in) / ΔV_out - C_load - C_miller`, the mean over the waveforms. The
results are as good (of 2730 glitches per corner, 1021 pass on 0.3 of the supply at the fast one: 51 of them missed and 15 others
found, where the fit had 53 and 12), and an arc takes 0.03 to 0.04 ms.

Not measured: glitches on two inputs at once, beyond the rails, or behind a wire, and storage cells, whose stages feed back.

### 9.8 RES-08 findings: statistical timing against Monte-Carlo (December 2026)

Chains of ten SKY130 cells with the transistors' mismatch models, in ngspice (`tools/research/res08_monte_carlo.py`):
inverters with little load ("small") and with 50 fF ("loaded"), strong cells with 40 fF, and ten different
cells ("mixed"). Each path ran 1000 to 2000 times as a whole, and each of its stages 250 to 500 times alone. Typical is
25 °C and 1.80 V, slow -40 °C and 1.28 V. A deviation from 1000 runs is itself uncertain by 2 %, one from 250 by 4.5 %.

How far a path's deviation is from Monte-Carlo's, from its stages' own deviations in SPICE:

| Path, output edge | Typical: deviation | stages alone | with transitions | Slow: deviation | stages alone | with transitions |
|---|---|---|---|---|---|---|
| Loaded, fall | 45.7 ps | -27 % | -4 % | 1567 ps | -48 % | -5 % |
| Loaded, rise | 45.3 ps | -31 % | -6 % | 1440 ps | -46 % | 1 % |
| Strong, fall | 9.3 ps | -8 % | 0 % | 316 ps | -26 % | -1 % |
| Strong, rise | 6.8 ps | -22 % | -5 % | 194 ps | -46 % | -2 % |
| Mixed, rise | 14.1 ps | -10 % | -2 % | 494 ps | -18 % | -3 % |
| Small, fall | 7.8 ps | -27 % | -10 % | 273 ps | -49 % | -6 % |
| Small, rise | 8.2 ps | -26 % | -11 % | 248 ps | -41 % | -6 % |

- **Transitions have to vary too.** "Stages alone" is the root of the sum of the stages' variances, which takes them as
  independent. They aren't: a cell that is late also has a slower output, which makes the next one late. At
  the slow corner half of the deviation is missing without that. "With transitions" lets each
  stage's transition deviate in step with its delay, which is what issue 241 (`statistical_transitions`) builds.
- **STA itself**, with one ratio of deviation to delay for the inverter and each edge, on the paths of inverters, in % of the arrival:

  | | Loaded, fall | Loaded, rise | Small, fall | Small, rise |
  |---|---|---|---|---|
  | Typical: Monte-Carlo | 1.15 | 1.19 | 1.04 | 1.11 |
  | STA with transitions | 1.08 | 1.10 | 1.02 | 1.01 |
  | STA without | 0.79 | 0.79 | 0.77 | 0.78 |
  | Slow: Monte-Carlo | 4.9 | 5.0 | 4.9 | 4.6 |
  | STA with transitions | 4.3 | 4.5 | 4.2 | 4.2 |
  | STA without | 2.7 | 2.7 | 2.6 | 2.9 |

- **A ratio is a fair stand-in for LVF tables, but by edge.** At the typical corner it is 2.0 to 2.8 % for the cells of
  strength 1 on average, and 1.8 to 3.6 % at all but the slowest transition, and half of that for `inv_4`, which has four times the transistor
  width. At the slow corner rising outputs of inverting cells vary by 9 to 11 % and falling ones by 4 %: the p-channel
  transistors have little voltage left above their threshold. So give `create_sta_cell_variation` an `-rf` there, and bigger cells
  smaller ratios with `-cells`. At the library's slowest transitions a ratio means nothing, since the delay there can be near zero.
- **Skewness matters at the slow corner only.** It is at most 0.11 at the typical one, and 0.18 to 0.48 at the slow one, where the
  99.87 % point is 3.1 to 3.8 deviations from the mean instead of 3. The expansion of §5.9.4 gives 3.2 to 3.6
  for those, up to 0.2 off either way. It takes LVF moments; a ratio has none, so at a low supply `statistical_sigmas` 3.5 is
  the safer choice with ratios.
- **The libraries' delays** are another matter. At the slow corner SPICE's mean for the paths of inverters is 60 to 70 % later than STA's, since
  its rising inverter delays are 1.5 to 1.8 times the library's. Hence the percentages above: in ps STA's deviation there is
  about half of Monte-Carlo's.

Not measured: variation that a die's cells share (the models vary each transistor alone), checks, clock trees, and IHP's models. Only
paths of inverters were compared with STA itself; for the others the stages' deviations stand in for it.

### 9.9 RES-10 findings: finer crosstalk analysis (December 2026)

Seven designs routed with an open flow, coupling included (39 to 48 % of their capacitance): three in IHP's 130 nm process and
four in Nangate's 45 nm library. `tools/research/res10_crosstalk.tcl` times them with different options, and `res10_study.hpp`
works out the crosstalk again, in other ways, on up to 300 endpoints' worst setup paths, spread evenly over the list.

The crosstalk of a path in ps, on average:

| Design | Nets that count on them | As it is | At the path's own time | Every neighbour | Small ones by chance (0.1) | Every one, own time |
|---|---|---|---|---|---|---|
| IHP gcd | 516 | 65.6 | 40.0 (-39 %) | 96.8 | 83.8 | 61.1 |
| IHP aes | 2241 | 144.3 | 70.7 (-51 %) | 178.2 | 163.1 | 92.4 |
| IHP riscv32i | 5370 | 395.5 | 262.7 (-34 %) | 473.9 | 442.0 | 316.3 |
| Nangate gcd | 204 | 8.0 | 5.6 (-30 %) | 23.0 | 14.7 | 16.0 |
| Nangate aes | 843 | 23.3 | 13.5 (-42 %) | 49.0 | 32.8 | 33.4 |
| Nangate dynamic_node | 843 | 6.6 | 3.4 (-48 %) | 17.9 | 11.6 | 9.1 |
| Nangate ibex | 2651 | 96.3 | 51.3 (-47 %) | 185.2 | 131.4 | 92.3 |

- **A path's own time is worth the most:** 30 to 51 % of the crosstalk goes. The graph takes a net to switch at any time
  between its earliest and latest arrival, but a path gets there at one time. It is also safe to take only the path's latest arrival for setup:
  against the same neighbours at the same times, a net that starts later never ends earlier, so no earlier start ends later. Of 53,000
  earlier starts tried on three designs none did. For hold it is the earliest arrival. It belongs in `path_recalc`
  (issue 255), where a path has its own arrivals and transitions. The graph can't do it: a net has one delta there for all of its paths,
  and a path that comes earlier than the latest can lose more than it.
- **Many small neighbours add up.** The default `crosstalk_min_share` of 0.03 takes a neighbour as quiet below 3 % of the net's
  capacitance. Counting all of them adds 20 to 48 % for IHP's designs, and 92 to 188 % for Nangate's, where there are 17 to 33 neighbours a net and most are small.
  All of them at the worst time is unlikely. "By chance" lets those left out act as much as a random number of them would at three standard
  deviations, each switching against the net with a chance of 0.1: it adds 12 to 28 % and 36 to 84 %. With a chance of 0.5 it saves
  6 % at the most over counting them all. Counting them so with a chance of 0.1 is the default now (issue 256, §5.10.1). A limit on the number of neighbours, which there was then, hardly mattered:
  3 instead of 10 changes the slack lost by 5 % at the most.
  With the small ones as one aggressor and a chance of 1 the endpoints lose within 5 % of the slack they do with each one solved, and
  the worst slack is within 2.1 ps but for riscv32i (9 ps of 2300) and ibex (16 ps of 540).
- **Neighbours that depend on each other hardly matter.** Those that come from the net's own source over buffers and inverters, the same way
  up, can't switch against it, and of two that are always opposite only one can. Leaving those out saves 0 to 1.4 % of the crosstalk, and up to 3.4 % with every
  neighbour counted. Not worth the search, and `sta_crosstalk_ignore` objects can say it for a net where it does matter. Dependence through other gates wasn't looked at.
- **Clock nets** as neighbours do little here: without the nets of the clock tree the slack lost changes by 0.4 % at most, but for
  dynamic_node, where it is 16 %. They are timed like any other net, which stays.
- **Windows and passes:** taking neighbours to switch at any time costs 6 to 75 % more slack. A second pass changes the slack lost by
  1 to 4 %, and three more by 0.2 % at the most, so the default of 2 is right.

Not measured: these variants against SPICE. The engine's crosstalk itself was compared with it (issue 67), and the variants only change which neighbours
it is given and when they switch. The chance of 0.1 is an assumption, not a measurement of activity.

### 9.10 RES-06 findings: variation that near cells share (December 2026)

Statistical timing takes every cell's variation as independent of the others' (§5.9.3). Cells near each other may also vary together: a
part of σ whose correlation falls with their distance. The question is what a slack's σ misses without it.

**What was measured on silicon** (from the papers' abstracts and excerpts; the papers themselves weren't gone through):

- Ring oscillators and SRAM test chips at 90 nm show clear correlation, those at 65 and 45 nm little or none: from 90 to 45 nm the
  random part more than doubled while the systematic one fell
  ([Pang 2008](https://www2.eecs.berkeley.edu/Pubs/TechRpts/2008/EECS-2008-108.pdf),
  [Park 2009](https://people.eecs.berkeley.edu/~bora/Conferences/2009/CICC09-Park.pdf),
  [Qian 2009](https://people.eecs.berkeley.edu/~bora/Conferences/2009/SPIE09-Qian.pdf)).
- What looks like correlation is mostly a trend across the wafer that a die sees a piece of; without the trend none is left. A
  model of correlation by distance was up to 6.5 % off in timing
  ([Cheng et al.](https://nanocad.ee.ucla.edu/wp-content/papercite-data/pdf/j14.pdf)).
- Nothing public was found for 28 nm and below, nor a file format for such correlation.

**What it would do to a slack.** `tools/research/res06_spatial.py` works it out exactly for a launching and a capturing register, each behind its own
branch of the clock, with a shared part of correlation exp(-distance / reach). The slack's σ over that of independent cells, for a shared part of
0.2 and 0.5 of each cell's own σ, by the distance of the registers in reaches:

| Data cells, clock cells each side | 0.2: 0.1 | 0.2: 1 | 0.2: 3 | 0.5: 0.1 | 0.5: 1 | 0.5: 3 |
|---|---|---|---|---|---|---|
| 2, 8 (hold) | 1.01 | 1.03 | 1.04 | 1.05 | 1.16 | 1.21 |
| 2, 30 (hold, deep clock) | 1.02 | 1.09 | 1.13 | 1.09 | 1.50 | 1.65 |
| 20, 8 (setup) | 1.20 | 1.16 | 1.11 | 1.93 | 1.79 | 1.58 |
| 20, 8, beyond what a corner covers | 1.01 | 1.08 | 1.15 | 1.06 | 1.41 | 1.73 |

- **In a small region the shared part moves every cell alike.** Launch and capture clock cancel, so hold hardly notices. Setup
  does (the first number of row three), but that is what a slow corner is for: taken from the shared part at the launching register, little is left (row four).
- **What nothing covers grows with the distance**, most for deep clocks whose branches are far apart, and for long data paths.
- **It depends on both cells of a pair, but a factor for each cell that grows with the path's size can stand for it.** That is what Liberty's
  `ocv_derate_distance_group` gives, which a foundry's library has when its process needs it. By the public descriptions found it multiplies the
  delay itself as well as its σ, as it stands for differences from place to place, not for chance.

**So:** no model of correlation between cells. It would need a covariance for each pair of cells on a path (or tens of shared variables per
arrival), a reach and a share that no library or file gives, and by the measurements above there is little to model. Statistical
timing uses the libraries' distance tables instead (issue 60, §5.9.3).

Not checked: any foundry's data, and correlation between nets' variation (wires aren't varied at all).

### 9.11 RES-07 findings: the decks on Xyce (December 2026)

Xyce 7.10.0, built from its source, ran STA's decks beside ngspice 42: the golden ones of every kind (stage, path, clock, crosstalk and
glitch), and the library check's (§5.16.2) on SKY130 and GF180MCU with extracted cells.

- **It reads the decks as they are, but for one line, and STA reads every value it measures.** Xyce skips `.temp` with a
  warning and simulates at 27 °C. Its decks now have `.options device temp=`.
- **How far Xyce is from ngspice**, at the diagonal of the libraries' tables. SKY130 is 21 cells and 1,053 delays and as many slews, GF180MCU
  two cells and 72 of each:

| Library | Delay: median, 95 %, most | Slew: median, 95 %, most |
|---|---|---|
| SKY130 tt, 25 °C | 0.8, 2.3, 43 % (at most 3.7 ps where over 20 %) | 0.9, 2.7, 5.2 % |
| SKY130 ss, 100 °C | 0.7, 2.0, 5.6 % | 0.9, 2.8, 5.5 % |
| the same with `.temp` | 9.8, 22.5, 87 % | 12.0, 18.7, 22.7 % |
| GF180MCU tt 5.0 V, 25 °C | 0.2, 1.0, 2.5 % | 0.6, 0.9, 1.8 % |

- **Constraints:** the 20 setup and hold times of SKY130's `dfxtp_1`: at most 9 ps apart, 2.5 % at the median.

- **SKY130 is the further off, probably for its models:** they are of BSIM4 version 4.5, and Xyce says that it takes the oldest it
  has, 4.6.1. Not checked further.
- **A PDK's models are written for a simulator.** open_pdks has GF180MCU's for ngspice only, which Xyce refuses ("no valid model card").
  The foundry's repository has some for Xyce, under older names of the devices: the cells' netlist had to be renamed
  (`nfet_05v0` to `nmos_6p0`, `pfet_05v0` to `pmos_6p0`).
- One golden deck, `path_from_clock`, ends early on Xyce ("time step too small") with each of the six settings of its options tried. Its transistors are the simple ones of
  STA's tests, of level 1. STA reports such a deck as failed, by Xyce's exit code.

Not checked: HSPICE and Spectre, which need a licence. Their results are parsed from files written by hand after their
formats (`spice_results_test.cpp`), and their decks have never been simulated.

### 9.12 RES-09 findings: how near a library is to SPICE (December 2026)

STA's library check (§5.16.9) with `tools/research/res09_limits.tcl` and ngspice 42, on SKY130 and GF180MCU: 21 cells at the diagonal of their tables,
4 registers, latches and clock gates at the ends of theirs. Cells are extracted from their layouts; `fetch_pdk.sh gf180mcu-extracted` now
does that for GF180MCU too. These are errors of the libraries' own tables, with no design and no wires, so no comparison of paths can be nearer.

**Delays and transition times**, the library less SPICE. A delay's error is taken as a part of SPICE's delay, or of a fifth of the input's
transition time if that is more:

| Library | Delay: mean, median, 95 %, 99 % | Slew: mean, median, 95 % |
|---|---|---|
| SKY130 tt 1.80 V | 2.7, 5.6, 15.6, 22.7 % | 5.1, 6.6, 22.1 % |
| SKY130 ss 1.60 V, 100 °C | 0.0, 6.5, 16.9, 24.0 % | 2.9, 7.8, 21.0 % |
| SKY130 ff 1.95 V, -40 °C | 2.2, 5.8, 19.1, 28.0 % | 4.7, 6.9, 20.9 % |
| GF180MCU tt 5.0 V | 4.3, 3.6, 11.2, 17.9 % | 3.7, 2.0, 11.2 % |
| GF180MCU ss 4.5 V, 125 °C | 6.2, 5.2, 15.3, 20.5 % | 4.7, 2.7, 14.1 % |
| GF180MCU ff 5.5 V, -40 °C | 3.1, 2.6, 8.9, 14.3 % | 3.0, 1.6, 9.4 % |
| GF180MCU tt 3.3 V | 4.0, 3.2, 10.7, 16.5 % | 3.1, 1.2, 10.1 % |
| SKY130 tt, cells without their wires | 29.4, 24.8, 74.8, 92.5 % | 31.8, 24.6, 81.8 % |
| GF180MCU tt 5.0 V, cells without their wires | 36.4, 27.0, 107, 129 % | 27.2, 9.9, 98 % |

- **The cells' netlist matters more than anything else.** The PDKs' own netlists have no wire capacitance and are useless for this. A library
  whose median error is over 10 % has most likely been given such a netlist.
- All 145 of SKY130's `_1` cells are as the 21: mean 3.5 %, median 4.8 %, 95 % 15.6 %.
- GF180MCU's largest errors (`addf_1` from CI, 89 %) are at arcs without a `when`: the library doesn't say what the other inputs were.

**Limits.** The share of delays that a pair of `-tolerance` and `-time_tolerance` reports:

| Library | 5 %, 5 ps (default) | 10 %, 10 ps | 20 %, 20 ps |
|---|---|---|---|
| SKY130 tt, ss, ff | 46, 62, 49 % | 21, 22, 26 % | 3.0, 3.9, 5.7 % |
| GF180MCU tt, ss, ff at 5 V, tt at 3.3 V | 35, 53, 22, 32 % | 10, 20, 5, 10 % | 1.7, 3.7, 1.1, 3.2 % |

The default stays at 5 %: it is what a good comparison should reach, and these libraries don't. For finding what is wrong with a library or a setup,
20 % and 20 ps leaves few enough to look at one by one; `COMMANDS.md` says so.

**Constraint times**, the library less SPICE, in ps, at pushouts (how much later the output may switch):

| Library | Pushout | Mean | Median | 95 % | Most | Most that the library asks less by |
|---|---|---|---|---|---|---|
| SKY130 tt | 5 % | -14 | 38 | 144 | 324 | 324 |
| | 10 % | 6 | 28 | 119 | 157 | 157 |
| | 20 % | 9 | 28 | 113 | 157 | 157 |
| | 50 % | 22 | 30 | 139 | 279 | 157 |
| | 500 % | 37 | 36 | 139 | 855 | 157 |
| SKY130 ss | 10 % | -3 | 108 | 362 | 525 | 525 |
| | 50 % | 65 | 107 | 501 | 1004 | 525 |
| SKY130 ff | 10 % | -7 | 30 | 108 | 204 | 204 |
| | 50 % | 14 | 31 | 106 | 220 | 115 |
| GF180MCU tt 5.0 V | 5 % | 38 | 53 | 292 | 628 | 403 |
| | 10 % | 63 | 79 | 376 | 628 | 403 |
| | 20 % | 85 | 93 | 406 | 1037 | 403 |
| | 50 % | 107 | 98 | 437 | 1591 | 403 |
| | 500 % | 117 | 98 | 469 | 1764 | 403 |
| GF180MCU ss 4.5 V | 10 % | 126 | 144 | 661 | 1067 | 668 |
| | 50 % | 204 | 174 | 839 | 2785 | 668 |
| GF180MCU ff 5.5 V | 10 % | 39 | 51 | 253 | 442 | 270 |
| | 50 % | 68 | 65 | 270 | 1042 | 270 |

- **The default pushout of 10 % stays.** SKY130's libraries have no error on average there, at all three corners. GF180MCU's ask for more than SPICE at every
  pushout, least at 5 %; none explains it, so it may be a margin, or another way of measuring.
- **The glitch limit hardly matters**, so 10 % stays too. Between 5 and 30 % of the supply, 12 of SKY130's 90 values change by over 1 ps, by 29 ps at most.
  GF180MCU's median goes from 84 to 73 ps; about a fifth of its values change at each step (5, 10, 30 %), by up to 191 ps.
- **A single time limit fits no library.** The median error goes from 28 to 144 ps between these corners, and grows with the transition times: at SKY130 tt
  it is 12 ps where both are under a third of the table's largest, else 33 ps. A user has to give `-time_tolerance`; 150 ps covers 99 % of SKY130's
  values at tt, and 77 % of GF180MCU's.

Not checked: IHP SG13G2, whose models need another compiler; the mixed corners (sf, fs); a commercial library, whose
netlists and limits only its owner has. 8 to 10 of GF180MCU's 264 values fail at tt and ff, those of
`dffq_1` and `dffrnq_1` with equal transitions and the smallest load: ngspice gives up with "timestep too small" at a corner of an input's ramp.
The one deck looked at runs with a step of 2 ps in place of 1.

## 10. Milestones and issue catalogue

### 10.1 GitHub setup (done when the plan is approved)

- **Labels:** `area:infra`, `area:liberty`, `area:netlist`, `area:graph`, `area:sdc`,
  `area:scenarios`, `area:parasitics`, `area:delaycalc`, `area:search`, `area:reports`,
  `area:spice`, `area:incremental`, `area:api`, `area:variation`, `area:si`,
  `area:upf`, `area:perf`, `area:docs`, `research`, `layout-engine` (+ existing
  `enhancement`).
- **Milestones:** M0 Foundations, M1 Liberty, M2 Netlist & graph, M3 SDC, M4 Scenarios
  & parasitics, M5 Delay calculation, M6 Search & checks, M7 Reports & queries, M8 SPICE
  correlation, M9 Incremental, M10 C++ API, M11 Variation, M12 Signal integrity, M13 UPF
  & multi-voltage, M14 Hardening, plus Research.
- LE-1…10 are created in `SynthoSilicon/layout_engine`; a tracking issue in `sta` links
  them.
- Each issue body = Summary, Scope, Design (link to the PLAN.md section), Acceptance
  criteria, Depends on (issue links), and the line "Implement per `sta/plans/PLAN.md`;
  update the plan if reality differs."

### 10.2 Order and dependencies

```
LE: LE-6, LE-4, LE-7, LE-10, LE-8 (all before STA-006); then LE-1, LE-9 (needs LE-4, LE-7), LE-5, LE-2, LE-3 (all merged);
   LE-11 (merged)
M0: STA-001 → {STA-002, STA-003, STA-005}; STA-003 → STA-004;
    STA-006 (needs 001 and LE-4, LE-6, LE-7, LE-8, LE-10)
M1: STA-010 → STA-011 (needs 006) → {STA-012, STA-013, STA-014, STA-015, STA-016} → STA-017
M2: STA-020 (needs 017) → STA-021 → STA-022 ; STA-023 (needs 022 and LE-13)
M3: STA-030 (needs 003, 006) → STA-031 (needs 020) → {STA-032, STA-033, STA-034, STA-035} → STA-036
M4: STA-040 (needs 017, 030) → STA-018 (the liberty extension, §3.6) → STA-041 → STA-042 (needs LE-14); STA-043 dropped (§5.6.4)
M5: STA-050 (needs 021, 040, 041) → STA-051 → {STA-052, STA-053}
M6: STA-060 (needs 050, 032) → STA-061 → STA-062 → {STA-063, STA-064, STA-065, STA-067} → STA-066 (needs 067) ; STA-068 after 062
M7: STA-070 (needs 062, 067) → {STA-069, STA-071} → STA-072 ; STA-073 (needs 069; LE-5)
M8: STA-080 → STA-081 → STA-082 → STA-083 → {STA-084 → STA-085, STA-086}
M9: STA-090 → STA-091 → STA-092
M10: STA-100 (needs 091; LE-2/LE-3 for the consumer test)
M11: STA-110 → {STA-111, STA-112} → STA-113 ; STA-114 (needs 111, 112, 066)
M12: STA-120 → STA-121 → {STA-122, STA-123} → STA-124 (needs 084)
M13: STA-130 (the upf extension, §3.6) → STA-131 → STA-132 → STA-133 (needs 134) ; STA-134 (needs 017, 086)
M14: STA-140, STA-141, STA-142 (continuous; close at the end)
```

M11–M13 are independent of each other once M10 is done, and can be worked in any order.
STA-006 waits for LE-4, LE-6, LE-7, LE-8 and LE-10 (§6): every issue that adds or
uses a database class depends on it, so those five come first. Until they land, work on
what doesn't touch the schema: STA-001…STA-005 and the Liberty parser, STA-010. All ten
are merged (§6), so no interim is built. The saved constraint classes (STA-032 to
STA-035, and STA-040, STA-053, STA-111, STA-112 and STA-130 where they keep occurrence
references or reference lists) needed LE-11, now merged too.

### 10.3 Issues

Each entry: **title** · milestone · labels · depends on. Scope, then acceptance.

#### Layout Engine (repository `SynthoSilicon/layout_engine`)

**LE-1 · SDK: ship oneTBB headers and a `le::tbb` target for extensions** · M0 · layout-engine
- Scope: install the oneTBB headers matching the bundled `libtbb.so.12` into the prebuilt
  SDK (`include/third_party/tbb`); define `le::tbb` (headers + `le_sdk_tbb`) in
  `LayoutEngineConfig.cmake`, and alias it to `TBB::tbb` in source builds; document in
  `EXTENSION_SDK.md` (What's public, changelog: added without an API bump) that TBB
  parallelism in extensions is capped by `max_concurrency`; extend the SDK smoke test with
  an extension that runs a `tbb::parallel_for`.
- Acceptance: an extension with `LINK le::tbb` builds against both the prebuilt SDK and a
  source build. A test shows that its parallel_for never exceeds `set_max_concurrency 2`
  (observed thread count).

**LE-2 · Extension SDK: `ExtensionContext::other(name)` for cross-extension state** · M0 · layout-engine
- Scope: `ExtensionContext ExtensionContext::other(std::string_view extension) const` (same
  session handle, other name) and the same on `ExtGuiContext`; reject unknown extension
  names (`std::expected` or a logged error); docs and changelog.
- Acceptance: a test where extension A's listener stores data that extension B reads
  through `ctx.other("A").with_data<T>()`.

**LE-3 · Extension SDK: extensions can use a dependency's C++ API** · M0 · layout-engine
- Scope: `le_add_extension` links `<dep>_core` for every `[dependencies]` entry (include
  dirs and library); docs ("Calling another extension's C++"); the SDK smoke test gets two
  extensions where one calls the other's function.
- Acceptance: the smoke test passes with the prebuilt SDK and a source build; a
  dependency cycle is still refused by the manifest check.

**LE-4 · Occurrence identity: occurrence tokens, occurrence references and reference lists** · M0 · layout-engine
- Scope: §6 LE-4 (a)–(d). Tokens below the current schematic keep the path they were
  reached by; `get_<type>s` with `**` and patterns return one token per occurrence;
  references read from an occurrence are named in that occurrence; `occurrence=True`
  reference fields and `is_list=True` reference fields (plain and occurrence) in codegen,
  with generated tests, `-of`, chained `get_properties` paths and stale-id handling;
  `.full_name`. Update `hier_token_test.tcl` (its "second placement's path" check changes
  meaning) and the docs.
- Acceptance: on `hier_netlist.v`, `get_instances u_mid2/u_leaf` returns
  `instance:u_mid2/u_leaf` and its `.net` references name `u_mid2/...`; an extension
  class in the SDK smoke test stores an occurrence reference and a reference list, and
  both read back as tokens that resolve; existing LE tests pass.

**LE-5 · Extension SDK: computed properties** · M0 · layout-engine
- Scope: §6 LE-5: `Registry::add_property` on core and extension classes, used by
  `get_properties`, `report_properties`, `-filter`, sorting, the Properties panel and
  CSV; prefix rule on other owners' classes; the getter receives the occurrence path
  (with LE-4) and the caller's `ReadView`; docs and a `full` template example.
- Acceptance: a test extension adds `.demo_pin_count` to Instance; `get_properties`,
  `report_properties` and `get_instances -filter {.demo_pin_count > 2}` use it; a name
  without the prefix is refused.

**LE-6 · Codegen: session-managed classes, edit control, extension checks and batch create** · M0 · layout-engine
- Scope: §6 LE-6: `undoable=False`; `tcl_create`/`tcl_update`/`tcl_delete`;
  `read_only=True` fields; extension `create_check`/`update_check`/`delete_check`;
  `create_<type>_batch`; a schema whose classes are all session-only leaves no trace in
  `.led` files.
- Acceptance: generated tests for each option; `undo` after creating a session-managed
  object undoes the previous recorded step instead; a 1 M-object batch create is
  benchmarked; a design saved with a session-only extension opens in a build without it.

**LE-7 · Codegen: compact shared numeric arrays** · M0 · layout-engine
- Scope: §6 LE-7.
- Acceptance: an array held by an extension after its view closes is unchanged by a later
  update of the field; memory of 1 M objects with 32-element arrays measured against
  `std::vector`; `get_properties` and `report_properties` show them.

**LE-8 · Tcl: parent-scoped name tokens and extension "current" parents** · M0 · layout-engine
- Scope: §6 LE-8.
- Acceptance: an extension class with a `unique_per_parent` name under its own parent
  class gets `type:PARENT/NAME` tokens that resolve; with a current parent set,
  `type:NAME` resolves too; numeric tokens still resolve.

**LE-9 · Core parasitic classes `RcCorner` and `NetParasitics`** · M0 · layout-engine · depends LE-4, LE-7
- Scope: §5.6.1 classes (session-only), `docs/PARASITICS.md` contract, generated
  commands, a C++ builder helper in the SDK.
- Acceptance: generated tests; a test builds a three-node RC network with a coupling cap
  to another net through the SDK and reads it back by token.

**LE-10 · Codegen and Tcl: physical unit field types** · M0 · layout-engine
- Scope: §6 LE-10; `report_units` and an SDK call to set the session's user units.
- Acceptance: a `time` field set from Tcl as `1.5` with user units ns stores `1.5e-9`,
  reads back `1.5`, and `-filter {.t < 2}` matches it; changing the units changes the
  display, not the stored value.

**LE-13 · Flat connectivity across hierarchy** · M2 · layout-engine (layout_engine #481)
- Scope: §6 LE-13.
- Acceptance: on a design instantiating a module twice, each occurrence has its own leaf
  pins and merged nets; a net crossing two hierarchy levels is one merged net named
  after its highest segment; a caller's leaf set stops at a Design with a Schematic; an
  edit to the netlist gives a new snapshot, and no edit gives the same one.

**LE-14 · SPEF reader and writer** · M4 · layout-engine (layout_engine #490)
- Scope: §5.6.3, §6 LE-14. sta PR #124 (`src/parasitics/spef.*` and its tests) is the
  starting point.
- Acceptance: hand-written fixtures read (name map, units, triplets, `*R_NET`, ports,
  couplings on both nets); malformed files are errors with the line and make nothing;
  parallel parse == serial; reading again replaces in place, `-scale_*` and `-path`
  apply; write → read identity; unknown nets, pins and couplings reported with counts;
  one undo step.

#### M0 Foundations

**STA-001 · Skeleton, module layout and conventions** · M0 · area:infra
- Scope: replace the template command with the directory layout of §3.2; `Engine` and
  `SessionHolder` (§3.3) with `sta_reset`; the mutation listener stub; explicit source
  lists in `le_extension.cmake`; `le_extension.toml` description; the "This extension"
  section of `AGENTS.md` (pointing at this plan, listing §4 conventions);
  `docs/COMMANDS.md`, `docs/MESSAGES.md` skeletons.
- Acceptance: `le test sta` passes; `write_db` after creating an engine writes a `.led`
  with no STA data that opens in a new session (§4.4: no STA object exists until the
  user makes one).

**STA-002 · CI workflow** · M0 · area:infra · depends STA-001
- Scope: §8 jobs build-test (required) and the skeletons of tsan/spice/consumer
  (disabled until their issues).
- Acceptance: a green run on a PR; the README badge.

**STA-003 · Core utilities** · M0 · area:infra · depends STA-001
- Scope: SI units and user-unit conversion (§4.2); `MessageLog` and message commands
  (§4.5); `Error`; string interning; glob and regexp matching with `-nocase`; the Tcl-list
  codec (split and join with braces, quotes and backslashes, no Tcl dependency); table
  interpolation helpers.
- Acceptance: unit tests for each, including Tcl-list edge cases (nested braces,
  escaped spaces, Verilog escaped names) checked against outputs captured from real Tcl
  in a Tcl test.

**STA-004 · Parallel execution layer** · M0 · area:infra, area:perf · depends STA-003 (LE-1 optional)
- Scope: §4.3 API; TBB backend if `TARGET le::tbb`, else the `std::jthread` pool sized by
  `max_concurrency`; serial backend; deterministic reduction helpers.
- Acceptance: tests for correctness of `parallel_for` and reductions; a test that the
  observed concurrency ≤ `max_concurrency`; a sum is identical for 1, 2 and 8 workers.

**STA-005 · Synthetic test data generator and base fixtures** · M0 · area:infra · depends STA-001
- Scope: `tests/gen/gen_liberty.py` NLDM variant (§7.1) and the designs of §7.2 (Verilog +
  SDC); later issues extend both.
- The generator also writes `cells.v`: a Verilog module per cell with its ports and no
  body, so `read_verilog -netlist` resolves the cells without LEF (they become stub
  Schematics, which §5.2 treats as leaves).
- Acceptance: deterministic output (re-running gives identical files); a Tcl test reads
  each Verilog design with `cells.v` through `read_verilog -netlist` and `link`.

**STA-006 · Database schema foundation** · M0 · area:infra, area:api · depends STA-001, LE-4, LE-6, LE-7, LE-8, LE-10
- Scope: `schema_ext.py` (`VERSION = "0.1.0"`, `schema = "schema_ext.py"` in the
manifest) with the kind helpers of §4.4 and `StaAnalysis` holding every option of
§5.15; `src/model/`: reading options (defaults when no `StaAnalysis` exists),
`sta_set_option` with its parsing and checks, and the registration of STA's create and
update checks; the listener telling the change tracker that options changed;
`docs/OBJECTS.md`; the save-and-reload test of §4.4 and the golden `.led` file of
0.1.0; the command-name test of §4.9; the "Database classes" conventions in
`AGENTS.md` ("This extension"): naming (§4.9), kinds of class (§3.5.1), how to add a
class with its checks and invalidation. Helpers for occurrence references, batch
creation, shared arrays, scoped tokens and snapshot retention come with the first
class that needs each (STA-011, STA-032, STA-067), not before.
- Before starting: `le_project.lock` pins a Layout Engine with LE-4, LE-6, LE-7, LE-8
  and LE-10 merged (§8). Build none of their interims.
- Acceptance: `le test sta` builds LE from source with the schema and passes, including
  LE's generated tests for `StaAnalysis`; `sta_set_option`/`get_properties
  sta_analysis:sta .<option>` round-trip; `undo` reverts a `sta_set_option`; options
  survive `write_db`/`read_db`, and the golden file loads; a design saved before any
  `sta_set_option` holds no STA object; the command-name test fails on a deliberately
  bad name (`sta_get_x` or `sta_update_analysis`) in a unit test of the checker itself.

#### M1 Liberty

**STA-010 · Liberty lexer and streaming parser** · M1 · area:liberty · depends STA-003
- Scope: §5.1.1 incl. `include_file`, `define`, `define_group`, continuation, comments,
  gzip; error recovery; benchmark harness.
- Acceptance: unit tests on syntax corner cases and error messages with line numbers; the
  Nangate45 CCS library parses with zero errors (bench data, skipped without it);
  throughput measured and recorded.

**STA-011 · Liberty library classes, builder and compiled cache (NLDM)** · M1 · area:liberty · depends STA-010, STA-006
- Scope: §5.1.2: the library classes of §3.5.2 (`LibertyLibrary`, `LibertyCell`, `LibertyPin`,
  `LibertyPgPin`, `LibertyArc`, `LibertyTable`, `LibertyOperatingConditions`, `LibertyWireLoad`,
  …); the builder writing them in one batch; units, thresholds, operating conditions,
  templates, tables (interned arrays), cells, pins, buses and bundles, pg_pins (names
  only here), every timing type, wire loads, defaults, k-factors (stored); the
  `CompiledLibraries` cache and its rebuild from listener changes.
- Acceptance: synthetic library values round-trip into SI exactly, read back through
  `get_properties` (e.g. `[get_liberty_cells lib/INV_X1] .arcs.tables.values`); tables
  from templates with either index order; bus pins expanded; unsupported attributes
  counted; deleting a `LibertyLibrary` deletes its children and dirties what was bound to it.

**STA-012 · Liberty functions, sequentials and unateness** · M1 · area:liberty · depends STA-011
- Scope: §5.1.3.
- Acceptance: the expression parser against a table of strings; truth tables of every
  synthetic cell; register classification (flop, latch, master–slave, ICG, banks,
  statetable); inferred unateness equals the declared one on Nangate (bench).

**STA-013 · Liberty CCS timing data** · M1 · area:liberty · depends STA-011
- Scope: §5.1.4; the generator's CCS variant.
- Acceptance: vectors indexed correctly; the charge of each current vector matches
  C·V within 1 % on synthetic data; `-skip ccs` drops it (memory measured).

**STA-014 · Liberty LVF and Liberty AOCV data** · M1 · area:liberty · depends STA-011
- Scope: §5.1.5; the generator's LVF and AOCV variants.
- Acceptance: sigma tables per `sigma_type`; moments tables; `ocv_derate` groups
  attached to cells (and the library default).

**STA-015 · Liberty noise data (CCSN and legacy)** · M1 · area:liberty · depends STA-011
- Scope: §5.1.6; the generator's noise variant.
- Acceptance: groups stored with their 2-D, 3-D and 4-D tables; legacy attributes parsed.

**STA-016 · Liberty multi-voltage attributes** · M1 · area:liberty · depends STA-011
- Scope: §5.1.7; the generator's LS and ISO cells at two voltages.
- Acceptance: pg_pins with types and voltage names; LS and ISO flags and pins; per-pin
  related rails.

**STA-017 · Library store and `liberty_read`** · M1 · area:liberty · depends STA-012…016, STA-004
- Scope: §5.1.8; parallel parsing, batch creation in file order; replacement;
  `-skip`; `liberty_report`. (`-corner`/`-min`/`-max` move to STA-040, which makes
  corners; `get_libs`/`get_lib_cells`/`get_lib_pins` to STA-031, inside the SDC
  interpreter.)
- Acceptance: loading N files in parallel gives the same objects (same order, same
  tokens) as serially; Tcl tests for the commands, errors, and generic access
  (`get_liberty_cells -filter {.area > 1}`); the Nangate45 import benchmark of §4.8.

**STA-018 · Move Liberty into the `liberty` extension** · M4 · area:liberty · depends STA-040
- Scope: §3.6. A new repository and extension (prefix `liberty`) takes §5.1's code,
  classes, commands, messages, test-data generator and libraries, benchmarks and
  docs, and the Liberty notes of §0 and §12. STA depends on it and renames every use
  in one pull request. `liberty_read -corner/-min/-max` goes: the new read command
  returns its libraries, and `update_sta_corner` lists them.
- Acceptance: the `liberty` extension's own tests pass in its repository. `le test sta`
  passes with STA depending on it by GitHub pin; no `StaLib*` class, `sta_lib_*` token
  or Liberty parser code is left in STA. Two extensions in one project share one copy
  of the libraries.

#### M2 Netlist and graph

**STA-020 · Flat netlist adaptor and `sta_bind`** · M2 · area:netlist · depends STA-017
- Scope: §5.2 in full.
- Acceptance: the `hier` fixture flattens with correct full names and merged nets; stub
  Schematic cells become leaves; black boxes are reported; name lookups (exact, glob,
  hierarchical) work; Placement mapping works on a DEF with hierarchical names;
  occurrence references convert to flat ids and back; a module instantiated twice gives
  each occurrence its own token, flat ids and timing.

**STA-021 · Timing graph construction** · M2 · area:graph · depends STA-020
- Scope: §5.3 vertices, edges, check arcs, per-corner binding and mismatch messages;
  CSR with overflow and tombstones.
- Acceptance: edge counts per fixture match hand counts; a bidirectional pin gives two
  vertices; a missing arc in corner 2 disables only there.

**STA-022 · Levelization and loop breaking** · M2 · area:graph · depends STA-021
- Scope: §5.3 levels and SCC loop breaking.
- Acceptance: levels on fixtures; the `loop` fixture breaks deterministically and is
  reported; `set_disable_timing` breaking the loop is respected (after STA-033; until then
  a unit-level edge disable).

**STA-023 · Build the flat netlist on Layout Engine's connectivity** · M2 · area:netlist · depends STA-022, LE-13
- Scope: `FlatNetlist::link()` binds Liberty cells over LE's snapshot (§5.2), with the
  same interface, and STA's own merging of nets goes.
- Acceptance: every STA-020 and later netlist, graph and SDC test passes unchanged; a
  merged net's segments, name and canonical occurrence match LE's on random designs and
  after edits; linking the Nangate45 benchmark design is no slower than before (§4.8).
- Done, on layout_engine #564.

#### M3 SDC

**STA-030 · SDC framework: command table, arguments, interpreters** · M3 · area:sdc · depends STA-003, STA-006
- Scope: §5.4.1–5.4.2; the `StaMode` class with its user-unit fields and the `default`
  mode (corners and scenarios come in STA-040); the `SdcContext` with its `WriteView`;
  `sta_read_sdc` (one undo step, all or nothing, `-continue_on_error`), `sta_sdc_eval`;
  `sdc_version`, `set_units`, `set_hierarchy_separator`, `current_design`,
  `current_instance`; error file:line; the pattern every
  later constraint class follows (fields, `source`, `sequence`, update check,
  invalidation function, `tcl_create` off).
- Acceptance: GoogleTest runs commands through the table without Tcl; a Tcl test sources
  an SDC with variables, loops and procs; an error reports file:line and leaves no
  objects; `undo` after `sta_read_sdc` removes everything it made; prefixes are accepted
  and ambiguous ones refused; LE's own `get_nets` in the main interpreter is untouched.

**STA-031 · SDC object access** · M3 · area:sdc · depends STA-030, STA-020
- Scope: §5.4.3 commands and options; `get_clocks` and `get_lib_*`
  (`get_libs`, `get_lib_cells`, `get_lib_pins`, from STA-017) return STA object tokens.
- Acceptance: a table-driven test per command and option on the `hier` fixture;
  performance of exact-name lookups (hashed) on bench
  data; returned tokens resolve with LE's `get_properties`.

**STA-032 · SDC clock commands** · M3 · area:sdc · depends STA-031
- Scope: the clock group of §5.4.5 as the clock classes of §3.5.2 (fields, update
  checks; timing behaviour in STA-060/062/065).
- Acceptance: each command's options map to object fields (unit tests); errors for
  inconsistent options (e.g. `-divide_by` with `-edges`), from the command and from
  `update_sta_clock`; waveform validation; `get_sta_clocks`, `delete_sta_clock` and undo
  behave as their SDC equivalents.

**STA-033 · SDC I/O delay and environment commands** · M3 · area:sdc · depends STA-031
- Scope: the I/O and environment group of §5.4.5 as classes of §3.5.2 (record the
  chosen semantics for tool-defined behaviours in the PR and in RES-01).
- Acceptance: object tests per command and option; `-add_delay` adds an object while a
  plain repeat updates the existing one; min/max/rise/fall splitting.

**STA-034 · SDC exceptions and path groups** · M3 · area:sdc · depends STA-031
- Scope: §5.4.6 as `StaException`/`StaExceptionPoint`/`StaPathGroup`, and
  priority.
- Acceptance: a priority table test; `-rise_through` and friends with their order kept
  in `through_index`; group_path defaults; `get_properties $e .points.pins` lists
  the points.

**STA-035 · SDC operating conditions, wire load, voltage, MV, power and area commands** · M3 · area:sdc · depends STA-031
- Scope: that group of §5.4.5 as classes of §3.5.2.
- Acceptance: object tests; `set_operating_conditions -analysis_type` recorded (STA
  always analyses min and max).

**STA-036 · `sta_write_sdc`, compiled constraints** · M3 · area:sdc · depends STA-032…035
- Scope: §5.4.7; the
  per-mode `CompiledSdc` built from the objects and patched from listener changes; each
  input class's invalidation function (consumed by STA-090).
- Acceptance: round trip on the fixtures and ISPD22 SDCs (bench), including after
  `update_sta_*` edits; every input class has an invalidation function (test).

#### M4 Scenarios and parasitics

**STA-040 · Corners, modes and scenarios** · M4 · area:scenarios · depends STA-017, STA-030
- Scope: §5.5: `StaCorner`, `StaSupplyVoltage`, `StaScenario` with generated create
  commands turned on and STA's create, update and delete checks (a used mode or corner
  can't be deleted); generated `create_sta_mode` for the `StaMode` class of STA-030;
  `current_sta_scenario`/`current_sta_mode` (LE-8); `sta_use_scenarios`; `sta_show_scenarios`;
  corners listing libraries with `update_sta_corner -library_names` (STA-018 dropped
  `sta_read_liberty -corner`).
- Acceptance: the default scenario is auto-created; `create_sta_corner`,
  `create_sta_scenario` and their checks (a scenario naming a missing mode is refused);
  two corners with different libraries bind different cells; mode interpreters are
  independent; `update_sta_scenario -active` and undo work.

**STA-041 · Parasitics from the database, and reduction** · M4 · area:parasitics · depends STA-020 (LE-9)
- Scope: §5.6.1–5.6.2; `ParasiticCache` fed by the listener; a mock extractor in tests
  writing objects. (LE-9 shipped first with the contract and the producer helper, so
  the interim classes and STA's own helper aren't needed.)
- Acceptance: Elmore and μ2 on trees match hand calculation; mesh moments match the
  tree result on a tree-shaped mesh and a dense solve on small meshes; π model matches the
  three moments; coupling de-duplication; replacing one net's object dirties only that
  net.

**STA-042 · Timing from SPEF read by Layout Engine** · M4 · area:parasitics · depends STA-041, LE-14
- Scope: §5.6.3. The reader and writer are LE-14's; STA has no SPEF code. Close sta
  PR #124 once LE has them.
- Acceptance: a Tcl test reads a hand-written SPEF with `read_spef`; STA's parasitics
  cache sees every net, its pins and couplings, with the same moments and π models as
  the networks written directly; AGENTS and COMMANDS point to LE's commands.

**STA-043 · (dropped)** · no wire-load models and no RC estimation in STA (§5.6.4, §3.6).
The no-RC fallback and `.sta_rc_source` are STA-050's.

#### M5 Delay calculation

**STA-050 · NLDM delay calc with lumped loads, ports and thresholds** · M5 · area:delaycalc · depends STA-021, STA-040, STA-041
- Scope: §5.7.1–5.7.2, §5.7.6–5.7.7; nets without RC (§5.6.4): pin loads only,
  `.sta_rc_source`, the count of such nets and the info message for ignored wire-load
  settings.
- Acceptance: closed-form synthetic delays reproduced exactly (lumped); a net without
  `NetParasitics` is timed with pin loads and reads `.sta_rc_source` `none`; threshold
  conversion tests (20–80 vs 30–70 libraries on one net); driving cell, `set_drive`,
  input transition; extrapolation counting.

**STA-051 · Effective capacitance and RC wire delay** · M5 · area:delaycalc · depends STA-050
- Scope: §5.7.3–5.7.4; `sta_explain_delay`.
- Acceptance: Ceff → C_tot as R → 0 and → C1 as R → ∞ (tests); the one-pole ramp
  response matches the analytic formula; the two-pole and one-pole fallbacks trigger on
  invalid moments; wire delay and slew of 20 RC networks driven by an ideal PWL ramp are within
  2 % of ngspice (a linear circuit, so no device models are needed; skipped without
  ngspice, which CI installs) and of an exact transient solution in the tests.

**STA-052 · CCS delay calculation** · M5 · area:delaycalc · depends STA-051, STA-013
- Scope: §5.7.5.
- Acceptance: on a lumped load, CCS delay matches the synthetic NLDM within 2 %;
  receiver C1/C2 switch at the threshold; coverage report of NLDM fallbacks.

**STA-053 · Overridden delays, transitions and checks** · M5 · area:delaycalc · depends STA-050
- Scope: §5.7.8: `StaDelayOverride`, `StaTransitionOverride`, `StaCheckOverride`
  with generated create commands and STA's create checks (arc resolution).
- Acceptance: absolute vs `-add` precedence; what reports mark; an override
  on a missing arc is refused; removal by `delete_sta_delay_override` and by undo give
  the same timing.

#### M6 Search and checks

**STA-060 · Clock propagation and generated clocks** · M6 · area:search · depends STA-050, STA-032
- Scope: §5.8.2.
- Acceptance: ideal and propagated latencies; senses through inverters and muxes;
  generated clock waveforms (divide, multiply, edges, invert, combinational); dependency
  ordering and cycle error.

**STA-061 · Arrival propagation, tags and case analysis** · M6 · area:search · depends STA-060, STA-022
- Scope: §5.8.1, §5.8.3; parallel per level; `sta_run` as a plain update
  (`-full`, `-scenarios`; snapshots come in STA-069).
- Acceptance: arrivals on fixtures match hand values; tag merging; case constants disable
  `when` arcs; results identical for 1 and 8 threads.

**STA-062 · Checks, clock relations, required times and slack** · M6 · area:search · depends STA-061
- Scope: §5.8.4 incl. the multicycle matrix.
- Acceptance: a table test of setup/hold relations for clock pairs (same, divided,
  multiplied, phase-shifted, falling-edge capture, multicycle combinations); output
  delays; uncertainties; path groups.

**STA-063 · Exceptions engine** · M6 · area:search · depends STA-062, STA-034
- Scope: §5.8.5.
- Acceptance: the exception test matrix (types × point kinds × rf × priority pairs) on
  fixtures.

**STA-064 · Latches and time borrowing** · M6 · area:search · depends STA-062
- Scope: §5.8.6.
- Acceptance: the `latchy` fixture's borrow values; max_time_borrow; a latch loop
  converges.

**STA-065 · Clock gating, data, pulse width, period, no-change, skew and async checks** · M6 · area:search · depends STA-062
- Scope: §5.8.7.
- Acceptance: the `gated` fixture (inferred and ICG); data checks; MPW with CRPR (after
  STA-066, a follow-up test); recovery/removal on DFFR.

**STA-066 · CRPR** · M6 · area:search · depends STA-067
- Scope: §5.8.8.
- Acceptance: credits on a reconvergent clock fixture by hand; the refinement gives
  exactly the best per-path value (checked against exhaustive enumeration on small
  designs); same-transition vs any.

**STA-067 · Path enumeration** · M6 · area:search · depends STA-062
- Scope: §5.8.10 (the engine's `TimingPath`; database objects are STA-069).
- Acceptance: on small designs, the k-worst list equals brute-force enumeration; filters;
  distinct routes; deterministic order.

**STA-068 · Electrical limits and the audit of the constraints** · M6 · area:search · depends STA-062
- Scope: §5.8.9.
- Acceptance: each check category triggered by a fixture; limit precedence.

#### M7 Reports and queries

**STA-070 · Report framework and `sta_paths`** · M7 · area:reports · depends STA-062, STA-067
- Scope: §5.13.1–5.13.2.
- Acceptance: reference reports for every option and column; a test that the
  amounts add up; `-file/-append`; units follow `set_units`.

**STA-071 · Constraint, QoR, clock and diagnostic reports** · M7 · area:reports · depends STA-070, STA-068
- Scope: §5.13.3 (variation, SI, MV reports are added by their issues), and unconstrained
  paths in `sta_paths` (`time_unconstrained_data`).
- Acceptance: golden reports per command.

**STA-069 · `sta_run` snapshots: summaries, timing paths and points** · M7 · area:reports, area:api · depends STA-070, STA-006
- Scope: the result classes `StaSnapshot`, `StaSummary`, `StaPath`,
  `StaPathStep` (§3.5.2); the snapshot-writing options of `sta_run`
  (§5.8.10) and their `StaAnalysis` defaults; `sta_paths -stored`; retention
  (`result_retention`, `keep`); `.stale`. (`sta_run` itself exists from
  STA-061 as a plain update.)
- Acceptance: the §3.5.4 script runs and prints the same points as `sta_paths`;
  `get_sta_paths -filter {.slack < 0}` and `-of` a snapshot work; with the
  default retention only the newest snapshot exists; results never enter undo; a report
  or computed property after a design edit leaves the snapshot `.stale` without writing;
  a stale path still reads its values; the snapshot benchmark of §4.8.

**STA-072 · Violation, delay-calculation and message objects; LE report tables** · M7 · area:reports, area:api · depends STA-069, STA-071
- Scope: `StaViolation` and `-max_violations`, `StaDelayCalculation` and
  `-delay_calculation` in `sta_run`'s snapshot; `StaMessage` objects (§4.5);
  §5.13.4.
- Acceptance: Tcl tests; `get_sta_violations` after `sta_run` matches
  the text reports of failing checks; a point's `.delay_calculation` matches
  `sta_explain_delay`; report tables appear in LE's `get_report_tables` and
  are not written by `write_db`.

**STA-073 · Computed properties** · M7 · area:api · depends STA-062, STA-069 (LE-5)
- Scope: §3.5.3 on Pin, Port, Instance and Net occurrences and on STA classes;
  evaluation in the current scenario; lazy update with the caller's view;
  `docs/OBJECTS.md` lists every property.
- Acceptance: each property equals the engine's value through `sta::Timing` and the
  matching `sta_paths` column on fixtures;
  `get_pins -filter {.sta_setup_slack < 0}` returns exactly the failing endpoints' cone
  pins; `report_properties` on a pin shows them; the 1M-pin filter benchmark of §4.8.

#### M8 SPICE correlation

**STA-080 · SPICE infrastructure: setup, subckt reader, dialects, runner, measurement parsing** · M8 · area:spice · depends STA-070
- Scope: §5.16.1: `StaSpiceSetup` and its child classes with generated create commands
  and STA's create checks; process runner with a job pool and timeouts; parsers for
  ngspice, HSPICE/Xyce `.mt0` and Spectre output (all but ngspice's from samples
  written by hand, RES-07); each simulator's command and results file. What a deck
  itself needs for each simulator comes with the decks (STA-082).
  `tools/fetch_pdk.sh` for SKY130, GF180MCU and IHP SG13G2 (§5.16.8, §7.3a).
- Acceptance: unit tests on sample netlists and outputs; runner tests with a fake simulator
  script (exit codes, timeouts, parallel limit).

**STA-081 · Arc sensitization and sequential initialization** · M8 · area:spice · depends STA-080, STA-012
- Scope: §5.16.4.
- Acceptance: every arc of every synthetic cell gets a correct vector (checked by
  evaluating the function); an unsensitizable case is reported.

**STA-082 · Stage, path and arc decks for delays and slews** · M8 · area:spice · depends STA-081
- Scope: §5.16.2–5.16.3 (stage, path, arc); the deck's dialect for each simulator
  (§5.16.1); correlation view; `manifest.tcl`.
- Acceptance: golden decks for fixtures; with ngspice present, the decks run and measure
  every quantity.

**STA-083 · Constraint decks: setup, hold, recovery, removal, clock gating** · M8 · area:spice · depends STA-082
- Scope: §5.16.5.
- Acceptance: bisection converges on a fake simulator with a known threshold; with
  ngspice and SKY130 (`STA_SPICE=1`), the setup time of `sky130_fd_sc_hd__dfxtp_1` is
  found within the resolution, and compared with its Liberty value.

**STA-084 · Correlation runner and report** · M8 · area:spice · depends STA-083
- Scope: §5.16.7, including `StaCorrelationRun`/`StaCorrelationResult` objects and
  `sta_read_spice_correlation`.
- Acceptance: the report from canned results (statistics, outliers, tolerance flags);
  failures per deck don't stop the run; result objects link to their paths and
  re-load from `results.tcl` in a new session.

**STA-085 · CI correlation with ngspice and SKY130** · M8 · area:spice, area:infra · depends STA-084, STA-002
- Scope: §5.16.8; record the first measured errors in RES-09.
- Acceptance: the nightly job runs end to end; delay correlation within the initial
  tolerance (5 % mean, 10 % max on stages), adjusted by RES-09.

**STA-086 · SPICE library check** · M8 · area:spice · depends STA-083, STA-017
- Scope: §5.16.9, `sta_run_spice_library_check`; arc decks without a design; library
  results in `StaCorrelationRun`. The voltage model it makes comes with STA-134.
- Acceptance: on SKY130 with ngspice (`STA_SPICE=1`), `inv_1`, `nand2_1` and `dfxtp_1`
  at the tt library's voltage match its tables within the RES-09 tolerances.

#### M9 Incremental

**STA-090 · Change tracking** · M9 · area:incremental · depends STA-036, STA-061
- Scope: §5.12.1: every input class's changes, from any source (command, generated
  update or delete, undo), through the listener.
- Acceptance: each change source produces the right dirty set (unit tests per row of the
  table); `everything` → full;
  `update_sta_clock -period` and re-running `create_clock` dirty the same set; undo
  restores the previous timing exactly.

**STA-091 · Incremental graph patching and propagation** · M9 · area:incremental · depends STA-090, STA-066
- Scope: §5.12.2.
- Acceptance: local edits touch only their cones (counted); WNS/TNS bookkeeping;
  threshold fallback to full.

**STA-092 · Incremental equivalence harness and latency benchmark** · M9 · area:incremental, area:perf · depends STA-091
- Scope: §5.12.3.
- Acceptance: 200-edit randomized runs on three fixtures in CI, bit-identical; latency
  measured on bench data.

#### M10 C++ API

**STA-100 · Public C++ API, documentation and consumer test** · M10 · area:api · depends STA-091, STA-072 (LE-2, LE-3 for the consumer extension)
- Scope: §5.14 (the three layers); `docs/API.md` with examples of reading STA objects
  through the generated database API.
- Acceptance: API tests through `Timing::of(session.handle())`; the view-safety rule is
  tested (a `*_cached` call inside a ReadView doesn't deadlock; a debug-build check catches
  misuse); a listener fires after updates; the consumer extension builds in CI once LE-2/3
  are released.

#### M11 Variation

**STA-110 · `set_timing_derate` semantics and derate reporting** · M11 · area:variation · depends STA-070
- Scope: §5.9.1, plus the `set_timing_derate` options used by §5.9.2–5.9.3
  (`-aocvm_guardband`, `-pocvm_guardband`, `-pocvm_coefficient_scale_factor`), which the
  SDC 2.2 specification includes.
- Acceptance: precedence and increment tests; the Derate column; cell-check derates on
  setup/hold.

**STA-111 · AOCV** · M11 · area:variation · depends STA-110, STA-014
- Scope: §5.9.2; Liberty `ocv_derate` applied; `StaDepthDerate` and
  `create_sta_depth_derate`; `sta_depth_derates`. No side-file reader.
- Acceptance: GBA depths and distances by hand on fixtures; table lookup and guardband;
  a Tcl table and a Liberty `ocv_derate` with equal data give the same results;
  precedence; the create check rejects bad axes.

**STA-112 · POCV/SOCV and LVF sigma** · M11 · area:variation · depends STA-110, STA-014, STA-066
- Scope: §5.9.3; `StaCellVariation`; the sigma
  column and path-object fields. No side-file reader.
- Acceptance: path σ = √Σσ² by hand; statistical CRPR; LVF tables vs ratios
  (LVF wins); n-sigma slack.

**STA-113 · LVF moments (mean shift, skewness)** · M11 · area:variation · depends STA-112
- Scope: §5.9.4.
- Acceptance: cumulant sums and Cornish–Fisher quantiles against a numeric reference
  (sampled skew-normal) within 1 %.

**STA-114 · Path-based analysis (PBA)** · M11 · area:variation · depends STA-111, STA-112, STA-066
- Scope: §5.9.5.
- Acceptance: PBA slack ≥ GBA slack always; exhaustive equals brute force on small
  designs; the per-endpoint cap is reported.

#### M12 Signal integrity

**STA-120 · SI infrastructure: aggressors, windows, iterations** · M12 · area:si · depends STA-091, STA-042
- Scope: §5.10.1, including `StaCrosstalkIgnore` objects (generated
  `create_sta_crosstalk_ignore`).
- Acceptance: filtering by ratio, count and exclusivity; windows across clocks;
  iterations stop as specified.

**STA-121 · Victim network solver and driver/holding resistance** · M12 · area:si · depends STA-120, STA-015
- Scope: §5.10.2.
- Acceptance: the closed form matches the solver on a lumped case within 1 %; trees and
  networks with loops match a dense solution; R_h from CCSN vs NLDM.

**STA-122 · Crosstalk delta delay and delta slew** · M12 · area:si · depends STA-121
- Scope: §5.10.3; the Delta column; `sta_crosstalk_nets`;
  the neighbours in `sta_explain_delay`.
- Acceptance: deltas positive for opposite-direction aggressors (late) and negative for
  same-direction (early); alignment honours windows; dynamic derates applied.

**STA-123 · Glitch analysis and `sta_glitches`** · M12 · area:si · depends STA-121
- Scope: §5.10.4; noise violations in `sta_run`'s snapshot as
  `StaGlitch`/`StaNeighbour` objects.
- Acceptance: aggregation with overlapping and disjoint windows; thresholds from
  immunity tables vs the default; four glitch types.

**STA-124 · SI correlation decks** · M12 · area:si, area:spice · depends STA-122, STA-123, STA-084
- Scope: §5.16.6.
- Acceptance: golden decks; with ngspice, delta and glitch measured on the SI fixture.

#### M13 UPF and multi-voltage

**STA-130 · The `upf` extension: power-intent classes and reader** · M13 · area:upf · depends STA-030, STA-020, LE-13
- Scope: §3.6 and §5.11.1. A new repository and extension (prefix `upf`) holds the
  power-intent classes of §3.5.2, written by UPF commands (one undo step per file),
  with its own interpreter. STA depends on it.
- Acceptance: the `mv` fixture's UPF loads in the `upf` extension's own tests; scoping;
  UPF commands with no effect are recorded and warned about once, and unknown ones are
  errors; STA reads the power intent through the dependency.

**STA-131 · Supply resolution** · M13 · area:upf · depends STA-130, STA-016
- Scope: §5.11.2.
- Acceptance: every pin's rail on the `mv` fixture; netlist PG connections vs UPF
  connections; power switches.

**STA-132 · Power states and scenario voltages** · M13 · area:upf · depends STA-131, STA-040
- Scope: §5.11.3.
- Acceptance: voltages per scenario by precedence; OFF domain handling; isolation
  constants.

**STA-133 · Multi-voltage timing, MV checks and `sta_voltages`** · M13 · area:upf · depends STA-132, STA-050, STA-134
- Scope: §5.11.4–5.11.5; MV decks use per-supply sources (§5.16.3); interpolation only
  through a voltage model, with its method and margins.
- Acceptance: library selection by voltage; `voltage_scaling interpolate` without a
  model fails with `STA-UPF-021`; with one, interpolation between 0.9 V and 0.72 V
  libraries vs hand values including the margins; outside the model's range or gap is
  an error; the cross-domain shift; each MV check triggered by a fixture.

**STA-134 · Voltage models** · M13 · area:upf · depends STA-017, STA-086
- Scope: §5.11.6; `StaVoltageModel` (made only by analysis; its update check only
  raises margins); `sta_analyze_voltage_scaling` (leave-one-out, ≥ 3 libraries); the
  model from a `sta_run_spice_library_check` run, with that command's `-voltages`; `sta_show_voltage_models`; library
  hashes; `sta_write_voltage_models` and `sta_set_voltage_model`.
- Acceptance: leave-one-out on SKY130 ss −40 °C reproduces §9.2's statistics (from the
  research script) within 0.1 %; two libraries fail with a pointer to the SPICE check;
  libraries that differ in more than voltage are refused; margins can be raised but not
  lowered; a model written and sourced into a new session (and a new design) is equal
  field for field; a changed library refuses its model with `STA-UPF-022`, both from a
  `.led` file and from a model file; a bad `sta_set_voltage_model` fails with
  `STA-UPF-023` and changes nothing; a check at an in-between voltage on IHP SG13G2 (two
  libraries per corner; its models need OpenVAF's OSDI files in ngspice) gives the
  interpolation error there, recorded in §9.2 as the second process.

#### M14 Hardening

**STA-140 · Benchmarks and performance targets** · M14 · area:perf · depends STA-091
- Scope: §4.8 and §7.3; profile and fix the top hotspots; optional shared delay calc
  between scenarios if measured worthwhile.
- Acceptance: the benchmark JSON is committed; the targets met, or the plan updated with
  measured, justified ones.

**STA-141 · Determinism, sanitizers and parser fuzzing** · M14 · area:perf, area:infra · depends STA-091
- Scope: thread-count invariance tests across all reports; the TSan job enabled; fuzz-style
  random mutation tests for the Liberty, SPEF, SDC and UPF parsers (no crash, bounded
  errors). `tests/unit/hardening_test.cpp` has them, but for UPF, whose own are in the
  `upf` extension.
- Acceptance: CI jobs green.

**STA-142 · User guide and command reference** · M14 · area:docs · depends all
- Scope: `docs/USER_GUIDE.md` (flows: single corner, MCMM, SI, MV, correlation, and
  scripting with objects), `docs/COMMANDS.md`, `docs/OBJECTS.md` and `docs/MESSAGES.md`
  complete; the persistence test of §4.4 extended to a full flow.
- Acceptance: every registered `sta_*` command appears in `COMMANDS.md`, and every `Sta*`
  class and computed property in `OBJECTS.md` (tests compare `help` and the schema
  descriptor with the documents); the command-name test of §4.9 passes over every
  registered command.
- State: the guide is written but for power intent, which waits for STA-130 to STA-133.
  Its examples run as they are written (`tests/tcl/user_guide_test.tcl`), and
  `tests/unit/docs_test.cpp` and `tests/tcl/docs_test.tcl` compare the references with the
  schema, the messages and `help`.

#### Research (milestone Research, label `research`)

RES-01 … RES-12 as listed in §9. Each issue's acceptance: findings written into this
plan (the section it affects), and follow-up implementation issues created.

---

## 11. Risks

| Risk | Mitigation |
|---|---|
| Size: the engine is large; a medium-effort model may drift from the design | Small issues with explicit acceptance; the plan is the source of truth and is updated in PRs; reviews compare PRs with the cited section |
| Accuracy of Ceff and wire models vs SPICE | Correlation early (M8, right after reports), on open PDK data in CI |
| Proprietary formats and specs (SDC details, AOCV/POCV side files) | RES-01, from public sources only (§0 "Sources for formats"); parsers written to be tolerant; AOCV and POCV read from Liberty or set in Tcl, with no side-file readers (§5.9.2) |
| Legal exposure of an open-source implementation of vendor formats | §0 "Sources for formats": public sources only, nothing copied, no unlicensed sample files, sources recorded; legal review of the published spec terms before the first release |
| Memory on very large designs (LE's netlist already heavy, #401) | Compact arrays, float storage, lazy indexes, a memory benchmark in STA-140 |
| Tag explosion from exceptions | States only for `-from` pins and `-through`; a counter in `report_analysis_coverage`; benchmark on exception-heavy SDCs |
| LE releases needed for LE-1…LE-10 | STA pins an LE branch until a release has them (§8); LE-1, LE-2, LE-3, LE-5 and LE-9 have interims (§6) |
| STA-006 waits for five LE features, delaying most of STA | Do LE-6, LE-4, LE-7, LE-10 and LE-8 first; meanwhile STA-001…STA-005 and STA-010 need no schema |
| LE-4 (occurrence tokens) changes behaviour LE users may rely on (a shared module's objects named by their first path) | The definition object is unchanged and still resolves; only tokens gain the path they were reached by. LE's tests are updated in the same PR, and the change is called out in LE's changelog |
| Database overhead: per-object cost and change-log traffic for millions of library or parasitic objects | Arrays inside objects (LE-7) instead of one object per value; batch creation (LE-6); session-managed classes skip undo; benchmarks in §4.8 decide, and STA-140 may fold small classes into array fields if measured worthwhile |
| Two sources of truth (database objects and the engine's compiled form) drifting apart | Inputs reach the engine only through the listener; the equivalence harness (STA-092) also edits through `update_sta_*`, `delete_sta_*s` and undo |
| Full Layout Engine source builds slow CI and every PR | ccache and `.le/` caching (§8); accepted cost |
| Thread-safety bugs | Single-writer rules (§4.3), the TSan job, thread-count invariance tests |

---

## 12. References

Standards and formats:

- *Liberty User Guides and Reference Manual Suite*, version 2020.09, with its release
  notes, and the CCS timing (v3.4), CCS power (5.0) and CCSN (v1.4) characterization
  guidelines (Synopsys, via TAP-in): NLDM, CCS timing, power and noise, LVF,
  `ocv_derate`.
- *Synopsys Design Constraints* specification, version 2.2, with Synopsys's Tcl SDC
  parser, its SDC 1.1–2.1 command definitions and sample SDC files (Synopsys, via
  TAP-in).
- *ITF* (Interconnect Technology Format) book, 2015.06 (Synopsys, via TAP-in), for
  parasitic extraction inputs.

**Terms of the three TAP-in downloads.** Each comes with its own copy of the Synopsys
Open Source License, naming that format's specification and reference implementation:
Liberty, SDC and ITF respectively. (ITF's copy omits one patent-termination sentence.)
It allows reproducing them, making derivative works and distributing them, but a
derivative distributed as source must be under that licence, ship a copy of it and
carry Synopsys's copyright notice. So:
- our code is written independently and copies nothing (§0), so it isn't a derivative
  and keeps the extension's own licence;
- the licence's patent grant covers Synopsys's own contribution only, not an
  independent implementation;
- Synopsys's files (such as the sample SDCs) may be redistributed, but only under
  their licence: in their own directory, with that format's `license.txt` and the
  copyright notice, and never mixed into our own files. Ask before adding any.
- The SDC 2.2 PDF's own front page carries Synopsys's generic proprietary-documentation
  notice, which reads as stricter than the licence shipped with it. The legal review
  before the first release (§11) should settle which applies; until then, the
  documents are only read, as §0 requires anyway.

Open PDKs (Apache-2.0; §7.3a): SkyWater SKY130, GlobalFoundries GF180MCU and IHP
SG13G2, from their GitHub repositories; the fetch script records each commit used.

- IEEE 1801-2018, *Unified Power Format* (UPF 3.1).
- IEEE 1481-2019, *Integrated Circuit Delay and Power Calculation System* (SPEF).

Delay calculation:

- J. Qian, S. Pullela, L. Pillage, "Modeling the effective capacitance for the RC
  interconnect of CMOS gates", IEEE TCAD 1994.
- F. Dartu, N. Menezes, L. Pileggi, "Performance computation for precharacterized CMOS
  gates with RC loads", IEEE TCAD 1996.
- P. O'Brien, T. Savarino, "Modeling the driving-point characteristic of resistive
  interconnect for accurate delay estimation", ICCAD 1989.
- W. C. Elmore, 1948. L. Pillage, R. Rohrer, "Asymptotic waveform evaluation", IEEE TCAD
  1990.
- C. Alpert, A. Devgan, C. Kashyap, "RC delay metrics for performance optimization",
  IEEE TCAD 2001 (D2M).
- C. Kashyap et al., "Closed-form expressions for extending step delay and slew metrics
  to ramp inputs for RC trees", IEEE TCAD 2004 (PERI).

Timing analysis:

- T.-W. Huang, M. D. F. Wong, "OpenTimer: a high-performance timing analysis tool",
  ICCAD 2015, and "UI-Timer 1.0: an ultrafast path-based timing analysis algorithm for
  CPPR", IEEE TCAD 2016.
- T.-W. Huang et al., "OpenTimer v2: a new parallel incremental timing analysis engine",
  IEEE TCAD 2021 (MIT licence).
- TAU 2014 (CPPR) and TAU 2015 (incremental timing) contest papers.
- D. Eppstein, "Finding the k shortest paths", SIAM J. Computing 1998.
- C. Visweswariah et al., "First-order incremental block-based statistical timing
  analysis", DAC 2004; C. E. Clark, "The greatest of a finite set of random variables",
  Operations Research 1961.
- E. A. Cornish, R. A. Fisher, "Moments and cumulants in the specification of
  distributions", 1938.
- Synopsys AOCV and POCV white papers, for the depth/distance and sigma
  models.

Signal integrity:

- A. Devgan, "Efficient coupled noise estimation for on-chip interconnects", ICCAD 1997.
- A. Vittal, M. Marek-Sadowska, "Crosstalk reduction for VLSI", IEEE TCAD 1997.
- R. Alexander, "Diagonally implicit Runge-Kutta methods for stiff O.D.E.'s", SIAM J.
  Numerical Analysis 1977.
- J. Cong, D. Z. Pan, P. V. Srinivas, "Improved crosstalk modeling for noise constrained
  interconnect optimization", ASP-DAC 2001 (2-π model).
- S. Sirichotiyakul et al., "Driver modeling and alignment for worst-case delay noise",
  DAC 2001.
- P. D. Gross et al., "Determination of worst-case aggressor alignment for delay
  calculation", ICCAD 1998.

Tools (references only; see §0 on licences): OpenSTA (GPL-3.0), OpenTimer (MIT),
ngspice, SkyWater SKY130 PDK (Apache-2.0).
