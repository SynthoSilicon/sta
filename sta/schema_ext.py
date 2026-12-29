"""sta's database classes, merged into Layout Engine's schema at build time.

Plan §3.5 is the catalogue; docs/OBJECTS.md documents every class and field.

Every class is made through one of the kind helpers below (plan §3.5.1),
which decide whether it is saved in .led files and recorded for undo:

- input_class:    what the user sets up (options, corners, modes, scenarios,
                  constraints, power intent, overrides, SPICE setups,
                  voltage models).
                  Saved, undoable.
- imported_class: data read from files that are read again in each session.
                  Session-only, never in undo history. (Liberty libraries are
                  the liberty extension's.)
- result_class:   what STA computes (snapshots, paths, violations, messages).
                  Session-only, never in undo history, never made by hand.

extend() fails the build if a class skips the helpers or overrides what its
kind decides (plan §4.4).

Saved classes have a schema history (schema_history/<VERSION>.json) and a
golden .led file per version (tests/data/led/<VERSION>/). Until sta's first
release the snapshot of VERSION is re-recorded instead of bumped (plan §4.4,
AGENTS.md "Database classes").
"""

from codegen.schema import Field, Klass

VERSION = "0.1.0"

INPUT = "input"
IMPORTED = "imported"
RESULT = "result"

# What each kind decides: (persistent, undoable).
_KIND_FLAGS = {
    INPUT: (True, True),
    IMPORTED: (False, False),
    RESULT: (False, False),
}


def _make(kind, name, description, fields, **options):
    persistent, undoable = _KIND_FLAGS[kind]
    for decided in ("persistent", "undoable"):
        if decided in options:
            raise ValueError(f"{name}: {decided} is decided by its kind ({kind}); don't pass it")
    if kind in (RESULT, IMPORTED):
        # Results are only made by sta_run and friends, imported
        # data only by the command that reads its file; neither is edited.
        options.setdefault("tcl_create", False)
        options.setdefault("tcl_update", False)
    if kind == IMPORTED:
        # Deleted only whole (a library, never one of its cells).
        options.setdefault("tcl_delete", False)
    klass = Klass(
        name=name,
        description=description,
        fields=fields,
        persistent=persistent,
        undoable=undoable,
        **options,
    )
    klass._sta_kind = kind
    return klass


def input_class(name, description, fields, **options):
    """A class the user sets up: saved and undoable."""
    return _make(INPUT, name, description, fields, **options)


def imported_class(name, description, fields, **options):
    """Data read from files each session: session-only, not undoable."""
    return _make(IMPORTED, name, description, fields, **options)


def result_class(name, description, fields, **options):
    """Something STA computes: session-only, not undoable, read-only in Tcl."""
    return _make(RESULT, name, description, fields, **options)


def enum(name, description, values, persistent=True):
    """An enum: the first value is the default of a field left unset.

    A saved class's enum must be saved too (persistent=True); an enum only
    session-only classes use is persistent=False.
    """
    return Klass(
        name=name,
        description=description,
        is_enum=True,
        persistent=persistent,
        fields=[Field(name=value, description=text, type="int", value=i) for i, (value, text) in enumerate(values)],
    )


def check_kinds(classes):
    """Returns what's wrong with sta's classes' kinds (plan §4.4), or []."""
    errors = []
    for klass in classes:
        if not klass.name.startswith("Sta") or klass.is_enum:
            continue
        kind = getattr(klass, "_sta_kind", None)
        if kind is None:
            errors.append(f"{klass.name} wasn't made by input_class, imported_class or result_class")
            continue
        persistent, undoable = _KIND_FLAGS[kind]
        if klass.persistent != persistent or klass.undoable != undoable:
            errors.append(
                f"{klass.name} is a {kind} class, so persistent={persistent} and undoable={undoable}"
                f" (it has persistent={klass.persistent}, undoable={klass.undoable})"
            )
    return errors


# ---------------------------------------------------------------------------
# Analysis options (STA-006): one StaAnalysis object holding every
# sta_set_option key (plan §5.15).
# ---------------------------------------------------------------------------

def _option(name, type, default, example, description, **extra):
    return Field(name=name, description=description, type=type, default=default, example=example, **extra)


def _analysis_enums():
    return [
        enum("StaDelayCalcModel", "How cell delays are calculated", [
            ("AUTO", "Composite current source models where the libraries have them, else tables"),
            ("NLDM", "Non-linear delay model tables, for every cell"),
            ("CCS", "As AUTO, with a warning for cells without current source models"),
        ]),
        enum("StaStatisticalTiming", "Whether timing is statistical", [
            ("AUTO", "On when the corner's libraries have LVF tables of cells' delays, or it has a StaCellVariation; off with aocv_enabled"),
            ("OFF", "Every delay is exact"),
            ("ON", "On, with an error when nothing says how much any cell's delay varies"),
        ]),
        enum("StaWireDelayModel", "How wire delays are calculated", [
            ("TWO_POLE", "Two-pole (D2M-style) delay and slew"),
            ("ELMORE", "Elmore delay (one pole)"),
        ]),
        enum("StaSharedClockEdges", "Which clock edges get credit for the clock path they share", [
            ("SAME", "Only those with the same transition at the last shared pin"),
            ("EITHER", "Either transition; the smaller credit is taken"),
        ]),
        enum("StaPathRecalc", "Which paths are timed again on their own, with the transitions they really have", [
            ("OFF", "None: a path has the worst transition of all the paths through each pin"),
            ("LISTED", "The paths a list has, chosen by their slack without it"),
            ("WORST", "As many as it takes to find each endpoint's worst paths by their own slack"),
        ]),
        enum("StaKeptChecks", "Which checks sta_run stores paths for by default", [
            ("BOTH", "Setup and hold"),
            ("HOLD", "Hold"),
            ("SETUP", "Setup"),
        ]),
        enum("StaVoltageScaling", "Timing at voltages no library was characterized at", [
            ("EXACT", "Only libraries characterized at the scenario's voltages"),
            ("INTERPOLATE", "Interpolate between libraries, where a voltage model allows it"),
        ]),
    ]


def _analysis():
    o = _option
    fields = [
        Field(
            name="name",
            description="Always sta: there is one StaAnalysis",
            type="str",
            example="sta",
            index=True,
            read_only=True,
        ),
        Field(
            name="top",
            description="The design being timed (set by sta_bind -top; unset: the current Layout's Design, else the current Schematic's)",
            type="Design",
            is_optional=True,
        ),
        o("link_allow_black_boxes", "bool", False, True,
          "Link placeholder instances (no design) as black boxes instead of failing (sta_bind -allow_black_boxes)"),
        # Delay calculation (§5.7)
        o("delay_calc_model", "StaDelayCalcModel", "AUTO", "NLDM", "Cell delay model"),
        o("wire_delay_model", "StaWireDelayModel", "TWO_POLE", "ELMORE", "Wire delay model"),
        o("table_extrapolation_warn", "double", 0.25, 0.5,
          "Warn when a table lookup extrapolates beyond its axis by more than this fraction of the axis range"),
        o("coupling_cap_factor", "double", 1.0, 2.0,
          "Multiplies coupling capacitance grounded for delay calculation when crosstalk analysis is off"),
        o("ignore_tristate_enables", "bool", False, True, "Ignore three-state enable and disable arcs"),
        o("async_pin_to_output_paths", "bool", False, True,
          "Time data through registers' preset and clear arcs (asynchronous set or reset pin to output)"),
        o("transition_lower_pct", "double", 10.0, 20.0,
          "Lower threshold (% of the swing) that SDC transitions and reported transitions are measured from"),
        o("transition_upper_pct", "double", 90.0, 80.0,
          "Upper threshold (% of the swing) that SDC transitions and reported transitions are measured to"),
        o("liberty_k_factor_scaling", "bool", False, True,
          "Scale library values by their k-factors when a corner's conditions differ from the library's"),
        # Clocks and checks (§5.8)
        o("clock_lcm_limit", "int", 1000, 500,
          "Most edges expanded to find a common period of two clocks; beyond it the nearest edges are used"),
        o("latch_max_iterations", "int", 10, 20, "Most passes of time borrowing through latch loops"),
        o("time_unconstrained_data", "bool", False, True, "Time data that no clock or input delay constrains"),
        # CRPR (§5.8.8)
        o("shared_clock_credit", "bool", True, False, "Give back what timing a shared clock path both late and early costs (CRPR)"),
        o("shared_clock_credit_edges", "StaSharedClockEdges", "SAME", "EITHER", "Which transitions at the last shared pin get the credit"),
        o("shared_clock_credit_below", "time", 0.0, 1e-10, "Work the credit out exactly for endpoints with slack below this"),
        # Variation (§5.9)
        o("aocv_enabled", "bool", False, True, "Derate cells and nets by the depth and distance of their paths, by their libraries' tables or by a StaDepthDerate"),
        o("aocv_default_distance", "double", 0.0, 100.0,
          "The distance in microns of a path none of whose cells is placed"),
        o("statistical_timing", "StaStatisticalTiming", "AUTO", "OFF", "Statistical timing: cells' delays vary, by their libraries' LVF tables or by a StaCellVariation"),
        o("statistical_sigmas", "double", 3.0, 4.0, "How many standard deviations worse than its mean statistical timing takes a path"),
        o("statistical_transitions", "bool", True, False, "In statistical timing a transition varies in step with its delay, and slows or speeds the next stage"),
        o("lvf_moments", "bool", True, False, "In statistical timing, use the libraries' mean shift, standard deviation and skewness tables (LVF)"),
        o("path_recalc", "StaPathRecalc", "OFF", "LISTED", "Time paths again on their own, with the transitions and derates they really have"),
        o("path_recalc_limit", "int", 10000, 100, "The most paths timed again at one endpoint with path_recalc worst"),
        # Signal integrity (§5.10)
        o("crosstalk", "bool", False, True, "Crosstalk delta delay and slew"),
        o("crosstalk_passes", "int", 2, 3, "Most passes of timing windows and crosstalk deltas"),
        o("crosstalk_min_share", "double", 0.03, 0.1,
          "A neighbour whose coupling is less than this fraction of the net's total capacitance is a small one"),
        o("crosstalk_small_chance", "double", 0.1, 0.2,
          "How likely each small neighbour is taken to switch with the net, for how many of them count together; 0: they are quiet"),
        o("crosstalk_any_time", "bool", False, True, "Treat every neighbour as switching at any time"),
        o("glitches", "bool", False, True, "Glitch analysis"),
        o("glitch_min_height", "double", 0.3, 0.4,
          "Glitch height, as a fraction of the supply, reported when a receiver has no noise immunity data"),
        o("follow_glitches", "bool", True, False,
          "Follow glitches through gates whose library has CCS noise data: one that dies out before a register or port doesn't fail"),
        # Multi-voltage (§5.11.4)
        o("voltage_scaling", "StaVoltageScaling", "EXACT", "INTERPOLATE",
          "Timing at voltages no library was characterized at"),
        # Incremental (§5.12)
        o("inc_full_threshold", "double", 0.3, 0.5,
          "Re-time everything when more than this fraction of the graph changed"),
        # Reports (§5.13)
        o("report_digits", "int", 3, 4, "Digits after the decimal point in reports"),
        # Results (§5.8.10): the defaults of sta_run
        o("result_retention", "int", 1, 3, "How many snapshots are kept, apart from those marked keep"),
        o("keep_paths_per_group", "int", 10, 5, "Paths sta_run keeps per path group"),
        o("keep_paths_per_endpoint", "int", 1, 2, "Paths sta_run keeps per endpoint"),
        o("keep_checks", "StaKeptChecks", "BOTH", "SETUP", "Checks sta_run stores paths for"),
        o("max_violations", "int", 10000, 100, "Most violations sta_run keeps per kind"),
    ]
    return input_class(
        "StaAnalysis",
        "sta's analysis options: one object, sta_analysis:sta, made by the first sta_set_option",
        fields,
        # Made only by sta_set_option, which creates it on first use; deleting
        # it puts every option back to its default.
        tcl_create=False,
        tcl_plural="sta_analyses",
    )


# ---------------------------------------------------------------------------
# Modes and their constraints (STA-030, plan §3.5, §5.4): StaMode holds what
# an SDC file sets for the whole mode (units, hierarchy separator, current
# design and instance, sdc_version) and one child list per constraint class.
# ---------------------------------------------------------------------------

# Constraint classes, children of StaMode, made by constraint_class() and
# appended here by STA-032...STA-035: (class, child list name in StaMode).
CONSTRAINTS = []


def constraint_class(name, description, list_name, fields, **options):
    """A constraint: a saved, undoable child of its StaMode (plan §5.4.4).

    Every constraint keeps the `source` (file:line) and `sequence` (order in
    its mode) of the SDC command that made it, for reports, priorities and
    sta_write_sdc. It is made only by its SDC command, so there's no
    generated create command; users may update and delete it (STA's update
    check validates), which the change tracker reports as a constraint change.
    """
    options.setdefault("tcl_create", False)
    klass = input_class(
        name,
        description,
        [
            Field(name="mode", description="The mode it belongs to", type="StaMode", parent=list_name),
            Field(name="source", description="file:line of the SDC command that made it", type="str", example="top.sdc:12", read_only=True),
            Field(name="sequence", description="Its order among its mode's constraints", type="int", example=7, read_only=True),
        ]
        + fields,
        **options,
    )
    CONSTRAINTS.append((klass, list_name))
    return klass


def _targets(pins=True, ports=True, cells=False, nets=False, clocks=True, lib_cells=False, lib_pins=False):
    """The objects a constraint applies to (plan §5.4.4): occurrence references,
    clock names, and the names as the SDC gave them, kept so one whose
    reference no longer resolves can be reported."""
    fields = []
    if clocks:
        fields.append(Field(name="clocks", description="Clocks it applies to, by name", type="str", example="clk", is_list=True))
    if pins:
        fields.append(Field(name="pins", description="Pins it applies to", type="Pin", is_list=True, occurrence=True))
    if ports:
        fields.append(Field(name="ports", description="Top ports it applies to", type="Port", is_list=True))
    if cells:
        fields.append(Field(name="cells", description="Instances it applies to", type="Instance", is_list=True, occurrence=True))
    if nets:
        fields.append(Field(name="nets", description="Nets it applies to", type="Net", is_list=True, occurrence=True))
    if lib_cells:
        fields.append(Field(name="lib_cells", description="Library cells it applies to (LIB/CELL)", type="str", example="lib/INV_X1",
                            is_list=True))
    if lib_pins:
        fields.append(Field(name="lib_pins", description="Library pins it applies to (LIB/CELL/PIN)", type="str", example="lib/INV_X1/A",
                            is_list=True))
    fields.append(Field(name="objects", description="The objects as its SDC command named them (full names)", type="str",
                        example="u1/CK", is_list=True))
    return fields


def _constraint_enums():
    return [
        enum("StaRiseFall", "Which transitions a constraint applies to", [
            ("BOTH", "Rising and falling"), ("RISE", "Rising only (-rise)"), ("FALL", "Falling only (-fall)")]),
        enum("StaMinMax", "Which analysis a value applies to", [
            ("BOTH", "Both (no -min or -max)"), ("MIN", "Hold / early (-min)"), ("MAX", "Setup / late (-max)")]),
        enum("StaEarlyLate", "Source latency's arrival bound", [
            ("BOTH", "Both (no -early or -late)"), ("EARLY", "-early"), ("LATE", "-late")]),
        enum("StaSetupHold", "Which check a value applies to", [
            ("BOTH", "Both (no -setup or -hold)"), ("SETUP", "-setup"), ("HOLD", "-hold")]),
        enum("StaClockGroupsKind", "How set_clock_groups relates its groups", [
            ("ASYNCHRONOUS", "-asynchronous"), ("LOGICALLY_EXCLUSIVE", "-logically_exclusive"),
            ("PHYSICALLY_EXCLUSIVE", "-physically_exclusive")]),
        enum("StaClockSenseKind", "set_sense's sense", [
            ("POSITIVE", "-positive"), ("NEGATIVE", "-negative"), ("STOP_PROPAGATION", "-stop_propagation"),
            ("RISE_TRIGGERED_HIGH_PULSE", "-pulse rise_triggered_high_pulse"),
            ("RISE_TRIGGERED_LOW_PULSE", "-pulse rise_triggered_low_pulse"),
            ("FALL_TRIGGERED_HIGH_PULSE", "-pulse fall_triggered_high_pulse"),
            ("FALL_TRIGGERED_LOW_PULSE", "-pulse fall_triggered_low_pulse")]),
        enum("StaDrvKind", "Which design-rule limit", [
            ("MAX_TRANSITION", "set_max_transition"), ("MAX_CAPACITANCE", "set_max_capacitance"),
            ("MIN_CAPACITANCE", "set_min_capacitance"), ("MAX_FANOUT", "set_max_fanout")]),
        enum("StaCaseValue", "A case-analysis value", [
            ("ZERO", "0"), ("ONE", "1"), ("RISING", "rising: only rising transitions"), ("FALLING", "falling: only falling transitions"),
            ("DONT_CARE", "set_logic_dc: unknown, not propagated")]),
        enum("StaExceptionKind", "What a timing exception does", [
            ("FALSE_PATH", "set_false_path"), ("MULTICYCLE", "set_multicycle_path"), ("MAX_DELAY", "set_max_delay"),
            ("MIN_DELAY", "set_min_delay"), ("GROUP_PATH", "group_path")]),
        enum("StaAnalysisType", "set_operating_conditions -analysis_type (recorded; STA always analyses min and max)", [
            ("NONE", "Not given"), ("SINGLE", "single"), ("BC_WC", "bc_wc"), ("ON_CHIP_VARIATION", "on_chip_variation")]),
        enum("StaWireLoadKind", "Which wire-load setting", [
            ("MODEL", "set_wire_load_model"), ("MODE", "set_wire_load_mode"), ("MIN_BLOCK_SIZE", "set_wire_load_min_block_size"),
            ("SELECTION_GROUP", "set_wire_load_selection_group")]),
        enum("StaWireLoadMode", "set_wire_load_mode's mode", [
            ("TOP", "top: the top design's model for every net"), ("ENCLOSED", "enclosed: the smallest block enclosing the net"),
            ("SEGMENTED", "segmented: each block's model for its segment")]),
        enum("StaLevelShifterRuleKind", "set_level_shifter_strategy -rule", [
            ("ALL", "all"), ("LOW_TO_HIGH", "low_to_high"), ("HIGH_TO_LOW", "high_to_low")]),
        enum("StaDesignLimitKind", "Which design limit", [
            ("MAX_DYNAMIC_POWER", "set_max_dynamic_power"), ("MAX_LEAKAGE_POWER", "set_max_leakage_power"), ("MAX_AREA", "set_max_area")]),
        enum("StaPointRole", "Where an exception point set is on the path", [
            ("FROM", "-from: startpoints"), ("THROUGH", "-through: pins the path passes"), ("TO", "-to: endpoints")]),
    ]


def _clock_classes():
    """Clock constraints (STA-032, plan §5.4.5); timing meaning in STA-060/062/065."""
    def rf():
        return Field(name="rf", description="-rise / -fall", type="StaRiseFall", example="RISE")

    def min_max():
        return Field(name="min_max", description="-min / -max", type="StaMinMax", example="MAX")

    def time(name, description, **extra):
        return Field(name=name, description=description, type="time", example=2e-10, **extra)

    constraint_class("StaClock", "A clock: create_clock, or create_generated_clock with generated set", "clocks", [
        Field(name="name", description="Its name (-name, else its first source's name)", type="str", example="clk", index=True,
              unique_per_parent=True, read_only=True),
        time("period", "Its period (a generated clock's is derived when its master's is known)"),
        Field(name="waveform", description="Its edge times within one period, rising first", type="time", example=5e-10,
              is_list=True),
        Field(name="source_pins", description="Pins it is defined on", type="Pin", is_list=True, occurrence=True),
        Field(name="source_ports", description="Top ports it is defined on", type="Port", is_list=True),
        Field(name="source_objects", description="Its sources as the SDC named them", type="str", example="clk", is_list=True),
        Field(name="add", description="-add: kept alongside other clocks on the same sources", type="bool", example=True),
        Field(name="comment", description="-comment", type="str", example="core clock"),
        Field(name="generated", description="Made by create_generated_clock", type="bool", example=True),
        Field(name="master_clock", description="-master_clock (empty: the clock reaching its master pin)", type="str",
              example="clk"),
        Field(name="master_pin", description="-source: the master pin", type="Pin", occurrence=True, is_optional=True),
        Field(name="master_port", description="-source when it is a top port", type="Port", is_optional=True),
        Field(name="master_object", description="-source as the SDC named it", type="str", example="clk"),
        Field(name="divide_by", description="-divide_by (0 when not given)", type="int", example=2),
        Field(name="multiply_by", description="-multiply_by (0 when not given)", type="int", example=2),
        Field(name="duty_cycle", description="-duty_cycle in percent, with -multiply_by (0 when not given)", type="double",
              example=40.0),
        Field(name="invert", description="-invert", type="bool", example=True),
        Field(name="preinvert", description="-preinvert (SDC 2.2): invert the master before dividing or multiplying", type="bool",
              example=True),
        Field(name="edges", description="-edges: master edge numbers (1 is the first rising edge)", type="int", example=3,
              is_list=True),
        Field(name="edge_shift", description="-edge_shift: shift of each edge", type="time", example=1e-10, is_list=True),
        Field(name="combinational", description="-combinational", type="bool", example=True),
    ])
    constraint_class("StaClockLatency", "set_clock_latency", "clock_latencies", _targets() + [
        time("value", "The latency"),
        rf(), min_max(),
        Field(name="source_latency", description="-source: source latency (else network latency)", type="bool", example=True),
        Field(name="early_late", description="-early / -late (source latency)", type="StaEarlyLate", example="LATE"),
        Field(name="dynamic", description="-dynamic: the jitter part of a source latency", type="time", example=1e-11),
        Field(name="for_clocks", description="-clock: only for these clocks (latency on pins)", type="str", example="clk",
              is_list=True),
    ], tcl_plural="sta_clock_latencies")
    constraint_class("StaClockUncertainty", "set_clock_uncertainty: on clocks or pins, or between two clocks", "clock_uncertainties",
                     _targets() + [
        time("value", "The uncertainty"),
        Field(name="setup_hold", description="-setup / -hold", type="StaSetupHold", example="SETUP"),
        Field(name="from_clocks", description="-from / -rise_from / -fall_from clocks (inter-clock form)", type="str",
              example="clka", is_list=True),
        Field(name="from_rf", description="-rise_from / -fall_from", type="StaRiseFall", example="RISE"),
        Field(name="to_clocks", description="-to / -rise_to / -fall_to clocks", type="str", example="clkb", is_list=True),
        Field(name="to_rf", description="-rise_to / -fall_to", type="StaRiseFall", example="FALL"),
        rf(),
    ], tcl_plural="sta_clock_uncertainties")
    constraint_class("StaClockTransition", "set_clock_transition: ideal transition at clock sinks", "clock_transitions",
                     _targets(pins=False, ports=False) + [time("value", "The transition"), rf(), min_max()])
    constraint_class("StaPropagatedClock", "set_propagated_clock: latency computed through the clock network",
                     "propagated_clocks", _targets())
    constraint_class("StaClockGroups", "set_clock_groups", "clock_groups", [
        Field(name="name", description="-name (generated when not given)", type="str", example="async1"),
        Field(name="kind", description="-asynchronous, -logically_exclusive or -physically_exclusive", type="StaClockGroupsKind",
              example="LOGICALLY_EXCLUSIVE"),
        Field(name="groups", description="Each -group: a Tcl list of clock names", type="str", example="clka clkb", is_list=True),
        Field(name="allow_paths", description="-allow_paths (asynchronous): time paths between the groups for SI", type="bool",
              example=True),
        Field(name="comment", description="-comment", type="str", example="test clocks"),
    ], tcl_plural="sta_clock_groups")
    constraint_class("StaClockSense", "set_sense (set_clock_sense): clock sense through pins", "clock_senses", _targets(ports=False) + [
        Field(name="sense", description="The sense", type="StaClockSenseKind", example="NEGATIVE"),
        Field(name="data", description="-type data: sense of data, not clocks", type="bool", example=True),
    ])
    constraint_class("StaIdealNetwork", "set_ideal_network", "ideal_networks", _targets(clocks=False, nets=True) + [
        Field(name="no_propagate", description="-no_propagate: only the given objects, not through combinational cells", type="bool",
              example=True),
    ])
    constraint_class("StaIdealLatency", "set_ideal_latency", "ideal_latencies", _targets(clocks=False) + [
        time("value", "The latency"), rf(), min_max()], tcl_plural="sta_ideal_latencies")
    constraint_class("StaIdealTransition", "set_ideal_transition", "ideal_transitions", _targets(clocks=False) + [
        time("value", "The transition"), rf(), min_max()])
    constraint_class("StaClockGatingCheck", "set_clock_gating_check: on the design (no objects), clocks, pins or cells",
                     "clock_gating_checks", _targets(cells=True) + [
        Field(name="setup", description="-setup margin", type="time", example=1e-10, is_optional=True),
        Field(name="hold", description="-hold margin", type="time", example=5e-11, is_optional=True),
        rf(),
        Field(name="active", description="-high / -low: the gating cell's enabling level (empty: inferred)", type="str",
              example="high"),
    ])
    constraint_class("StaMinPulseWidth", "set_min_pulse_width", "min_pulse_widths", _targets(cells=True) + [
        time("value", "The minimum width"),
        Field(name="level", description="-high / -low (empty: both)", type="str", example="high"),
    ])
    constraint_class("StaMaxTimeBorrow", "set_max_time_borrow: on latches, their pins or clocks", "max_time_borrows",
                     _targets(ports=False, cells=True) + [time("value", "The borrowing limit")])
    constraint_class("StaClockJitter", "set_clock_jitter (SDC 2.2)", "clock_jitters", _targets(pins=False, ports=False) + [
        Field(name="cycle", description="-cycle: cycle-to-cycle jitter", type="time", example=2e-11, is_optional=True),
        Field(name="duty_cycle", description="-duty_cycle: duty-cycle jitter", type="time", example=1e-11, is_optional=True),
    ])


def _io_classes():
    """I/O and environment constraints (STA-033, plan §5.4.5); meaning in §5.7 and STA-110."""
    def rf():
        return Field(name="rf", description="-rise / -fall", type="StaRiseFall", example="RISE")

    def min_max():
        return Field(name="min_max", description="-min / -max", type="StaMinMax", example="MAX")

    constraint_class("StaIoDelay", "set_input_delay or set_output_delay", "io_delays", _targets(clocks=False) + [
        Field(name="output", description="set_output_delay (else set_input_delay)", type="bool", example=True),
        Field(name="value", description="The delay", type="time", example=1e-10),
        Field(name="clock", description="-clock (empty: none)", type="str", example="clk"),
        Field(name="clock_fall", description="-clock_fall: relative to the clock's falling edge", type="bool", example=True),
        Field(name="level_sensitive", description="-level_sensitive", type="bool", example=True),
        rf(), min_max(),
        Field(name="add_delay", description="-add_delay: kept alongside delays relative to other clocks", type="bool", example=True),
        Field(name="network_latency_included", description="-network_latency_included", type="bool", example=True),
        Field(name="source_latency_included", description="-source_latency_included", type="bool", example=True),
        Field(name="reference_pin", description="-reference_pin", type="Pin", occurrence=True, is_optional=True),
        Field(name="reference_object", description="-reference_pin as the SDC named it", type="str", example="u1/CK"),
    ])
    constraint_class("StaPortLoad", "set_load: capacitance on ports or nets", "port_loads", _targets(pins=False, clocks=False, nets=True) + [
        Field(name="value", description="The capacitance", type="capacitance", example=1e-14),
        Field(name="pin_load", description="-pin_load: a port's pin capacitance", type="bool", example=True),
        Field(name="wire_load", description="-wire_load: a port's or net's wire capacitance", type="bool", example=True),
        Field(name="subtract_pin_load", description="-subtract_pin_load (nets)", type="bool", example=True),
        rf(), min_max(),
    ])
    constraint_class("StaDrivingCell", "set_driving_cell", "driving_cells", _targets(pins=False, clocks=False) + [
        Field(name="lib_cell", description="-lib_cell", type="str", example="BUF_X1"),
        Field(name="library", description="-library (empty: the first loaded with the cell)", type="str", example="lib"),
        Field(name="pin", description="-pin: the driving output (empty: the cell's only output)", type="str", example="Z"),
        Field(name="from_pin", description="-from_pin: the arc's input (empty: any)", type="str", example="A"),
        Field(name="input_transition_rise", description="-input_transition_rise", type="time", example=5e-11),
        Field(name="input_transition_fall", description="-input_transition_fall", type="time", example=5e-11),
        Field(name="dont_scale", description="-dont_scale", type="bool", example=True),
        Field(name="no_design_rule", description="-no_design_rule", type="bool", example=True),
        Field(name="clock", description="-clock (empty: any)", type="str", example="clk"),
        Field(name="clock_fall", description="-clock_fall", type="bool", example=True),
        rf(), min_max(),
    ])
    constraint_class("StaDrive", "set_drive: a drive resistance on input ports", "drives", _targets(pins=False, clocks=False) + [
        Field(name="value", description="The resistance", type="resistance", example=100.0), rf(), min_max()])
    constraint_class("StaInputTransition", "set_input_transition", "input_transitions", _targets(pins=False, clocks=False) + [
        Field(name="value", description="The transition", type="time", example=5e-11),
        Field(name="clock", description="-clock (empty: any)", type="str", example="clk"),
        Field(name="clock_fall", description="-clock_fall", type="bool", example=True),
        rf(), min_max(),
    ])
    constraint_class("StaFanoutLoad", "set_fanout_load", "fanout_loads", _targets(pins=False, clocks=False) + [
        Field(name="value", description="The fanout load", type="double", example=2.0)])
    constraint_class("StaPortFanoutNumber", "set_port_fanout_number", "port_fanout_numbers", _targets(pins=False, clocks=False) + [
        Field(name="value", description="The number of fanouts", type="int", example=4)])
    constraint_class("StaResistance", "set_resistance: on nets", "resistances", _targets(pins=False, ports=False, clocks=False, nets=True) + [
        Field(name="value", description="The resistance", type="resistance", example=50.0), min_max()])
    constraint_class("StaDrvLimit", "set_max_transition, set_max_capacitance, set_min_capacitance, set_max_fanout", "drv_limits",
                     _targets(cells=True) + [
        Field(name="kind", description="Which limit", type="StaDrvKind", example="MAX_CAPACITANCE"),
        Field(name="value", description="The limit, SI (seconds, farads; a count for fanout)", type="double", example=2e-13),
        Field(name="clock_path", description="-clock_path", type="bool", example=True),
        Field(name="data_path", description="-data_path", type="bool", example=True),
        rf(),
    ])
    constraint_class("StaCaseAnalysis", "set_case_analysis, set_logic_zero, set_logic_one, set_logic_dc", "case_analyses",
                     _targets(clocks=False) + [
        Field(name="value", description="The value", type="StaCaseValue", example="ONE"),
        Field(name="logic", description="Made by set_logic_*", type="bool", example=True),
    ], tcl_plural="sta_case_analyses")
    constraint_class("StaDisableTiming", "set_disable_timing", "disabled_timings",
                     _targets(clocks=False, cells=True, lib_cells=True, lib_pins=True) + [
        Field(name="from_pin", description="-from: an input pin name of the cells", type="str", example="A"),
        Field(name="to_pin", description="-to: an output pin name of the cells", type="str", example="Z"),
    ])
    constraint_class("StaDataCheck", "set_data_check", "data_checks", [
        Field(name="from_pins", description="-from pins (the related pin)", type="Pin", is_list=True, occurrence=True),
        Field(name="from_ports", description="-from ports", type="Port", is_list=True),
        Field(name="from_objects", description="-from as the SDC named it", type="str", example="u1/A", is_list=True),
        Field(name="from_rf", description="-rise_from / -fall_from", type="StaRiseFall", example="RISE"),
        Field(name="to_pins", description="-to pins (the constrained pin)", type="Pin", is_list=True, occurrence=True),
        Field(name="to_ports", description="-to ports", type="Port", is_list=True),
        Field(name="to_objects", description="-to as the SDC named it", type="str", example="u1/B", is_list=True),
        Field(name="to_rf", description="-rise_to / -fall_to", type="StaRiseFall", example="FALL"),
        Field(name="setup_hold", description="-setup / -hold", type="StaSetupHold", example="SETUP"),
        Field(name="clock", description="-clock (empty: any)", type="str", example="clk"),
        Field(name="value", description="The check value", type="time", example=1e-10),
    ])
    constraint_class("StaDerate", "set_timing_derate", "derates", _targets(ports=False, clocks=False, cells=True, nets=True, lib_cells=True) + [
        Field(name="value", description="The derate factor", type="double", example=1.05),
        Field(name="early_late", description="-early / -late", type="StaEarlyLate", example="LATE"),
        rf(),
        Field(name="cell_delay", description="-cell_delay (none of the three: cell and net delays)", type="bool", example=True),
        Field(name="net_delay", description="-net_delay", type="bool", example=True),
        Field(name="cell_check", description="-cell_check", type="bool", example=True),
        Field(name="clock", description="-clock (neither: clock and data paths)", type="bool", example=True),
        Field(name="data", description="-data", type="bool", example=True),
        Field(name="static_delay", description="-static: the delay without crosstalk (neither: both)", type="bool", example=True),
        Field(name="dynamic_delay", description="-dynamic: crosstalk deltas", type="bool", example=True),
        Field(name="increment", description="-increment: added to the base derate", type="bool", example=True),
        Field(name="min_period", description="-min_period (SDC 2.2)", type="bool", example=True),
        Field(name="min_pulse_width", description="-min_pulse_width (SDC 2.2)", type="bool", example=True),
        Field(name="aocvm_guardband", description="-aocvm_guardband (SDC 2.2)", type="bool", example=True),
        Field(name="pocvm_guardband", description="-pocvm_guardband (SDC 2.2)", type="bool", example=True),
        Field(name="pocvm_coefficient_scale_factor", description="-pocvm_coefficient_scale_factor (SDC 2.2)", type="bool", example=True),
        Field(name="pocvm_subtract_sigma_factor_from_nominal", description="-pocvm_subtract_sigma_factor_from_nominal (SDC 2.2; "
              "recorded, not applied)", type="bool", example=True),
    ])


EXTRA_INPUTS = []


def _condition_classes():
    """Operating conditions, wire load, multi-voltage, power and area (STA-035,
    plan §5.4.5). Library names are names: libraries aren't saved."""
    def min_max():
        return Field(name="min_max", description="-min / -max", type="StaMinMax", example="MAX")

    constraint_class("StaOperatingConditions", "set_operating_conditions", "operating_conditions",
                     _targets(pins=False, ports=False, clocks=False, cells=True) + [
        Field(name="condition", description="The condition for both analyses (the positional argument)", type="str", example="typical"),
        Field(name="max_condition", description="-max", type="str", example="slow"),
        Field(name="min_condition", description="-min", type="str", example="fast"),
        Field(name="library", description="-library", type="str", example="lib"),
        Field(name="max_library", description="-max_library", type="str", example="lib_ss"),
        Field(name="min_library", description="-min_library", type="str", example="lib_ff"),
        Field(name="analysis_type", description="-analysis_type (recorded; STA always analyses min and max)", type="StaAnalysisType",
              example="BC_WC"),
    ], tcl_plural="sta_operating_conditions")
    constraint_class("StaWireLoadSetting", "set_wire_load_model, _mode, _min_block_size or _selection_group", "wire_load_settings",
                     _targets(pins=False, clocks=False, cells=True) + [
        Field(name="kind", description="Which command", type="StaWireLoadKind", example="SELECTION_GROUP"),
        Field(name="name", description="The model's or selection group's name", type="str", example="5K"),
        Field(name="library", description="-library", type="str", example="lib"),
        min_max(),
        Field(name="wire_load_mode", description="set_wire_load_mode's mode", type="StaWireLoadMode", example="ENCLOSED"),
        Field(name="block_size", description="set_wire_load_min_block_size's area (library area units)", type="double", example=1000.0),
    ])
    constraint_class("StaVoltage", "set_voltage: a supply's voltage", "voltages", [
        Field(name="supplies", description="-object_list: the supply nets, by name (empty: the design's)", type="str", example="VDD",
              is_list=True),
        Field(name="value", description="The max-case voltage", type="voltage", example=0.81),
        Field(name="min_value", description="-min: the min-case voltage", type="voltage", example=0.99, is_optional=True),
    ])
    constraint_class("StaVoltageArea", "create_voltage_area", "voltage_areas", _targets(pins=False, ports=False, clocks=False, cells=True) + [
        Field(name="name", description="-name", type="str", example="va1", index=True, unique_per_parent=True, read_only=True),
        Field(name="coordinates", description="-coordinate: x1 y1 x2 y2 … in microns", type="double", example=10.0, is_list=True),
        Field(name="guard_band_x", description="-guard_band_x (microns)", type="double", example=1.0),
        Field(name="guard_band_y", description="-guard_band_y (microns)", type="double", example=1.0),
    ])
    constraint_class("StaLevelShifterRule", "set_level_shifter_strategy and set_level_shifter_threshold (one per mode)",
                     "level_shifter_rules", [
        Field(name="rule", description="-rule (default all)", type="StaLevelShifterRuleKind", example="LOW_TO_HIGH"),
        Field(name="threshold_voltage", description="set_level_shifter_threshold -voltage (default 0)", type="voltage", example=0.1),
        Field(name="threshold_percent", description="set_level_shifter_threshold -percent (default 0)", type="double", example=10.0),
    ])
    constraint_class("StaDesignLimit", "set_max_dynamic_power, set_max_leakage_power or set_max_area", "design_limits", [
        Field(name="kind", description="Which limit", type="StaDesignLimitKind", example="MAX_AREA"),
        Field(name="value", description="The limit: watts for power, library area units for area", type="double", example=1e-3),
    ])


def _exception_classes():
    """Timing exceptions and path groups (STA-034, plan §5.4.6); what they do to
    paths is STA-063's."""
    constraint_class("StaException", "set_false_path, set_multicycle_path, set_max_delay, set_min_delay or group_path", "exceptions", [
        Field(name="kind", description="What it does", type="StaExceptionKind", example="MULTICYCLE"),
        Field(name="setup_hold", description="-setup / -hold", type="StaSetupHold", example="HOLD"),
        Field(name="rf", description="-rise / -fall: the path's transition at its endpoint", type="StaRiseFall", example="RISE"),
        Field(name="start", description="-start: a multicycle counted in launch clock cycles", type="bool", example=True),
        Field(name="end", description="-end: a multicycle counted in capture clock cycles", type="bool", example=True),
        Field(name="multiplier", description="set_multicycle_path's path multiplier", type="int", example=2),
        Field(name="value", description="set_max_delay / set_min_delay's delay", type="time", example=2e-9),
        Field(name="ignore_clock_latency", description="-ignore_clock_latency", type="bool", example=True),
        Field(name="probe", description="-probe (SDC 2.2; recorded, not applied)", type="bool", example=True),
        Field(name="comment", description="-comment", type="str", example="async reset"),
        Field(name="group", description="group_path -name: the StaPathGroup's name", type="str", example="inputs"),
        Field(name="default_group", description="group_path -default: back to the default group", type="bool", example=True),
        _children("points", "StaExceptionPoint", "Its -from, -through (in order) and -to point sets"),
    ])
    EXTRA_INPUTS.append(input_class("StaExceptionPoint", "One -from, -through or -to set of a timing exception", [
        Field(name="exception", description="The exception it belongs to", type="StaException", parent="points"),
        Field(name="role", description="from, through or to", type="StaPointRole", example="THROUGH", read_only=True),
        Field(name="through_index", description="Its place among the exception's -through sets (0 first; 0 for from and to)",
              type="int", example=1, read_only=True),
        Field(name="rf", description="-rise_from, -fall_through, …: the transition at these points", type="StaRiseFall", example="FALL"),
    ] + _targets(cells=True, nets=True), tcl_create=False))
    constraint_class("StaPathGroup", "group_path -name: a path group", "path_groups", [
        Field(name="name", description="Its name", type="str", example="inputs", index=True, unique_per_parent=True, read_only=True),
        Field(name="weight", description="-weight (default 1)", type="double", example=2.0, default=1.0),
    ])


def _mode():
    fields = [
        Field(name="name", description="Its name; sta_read_sdc without -mode uses 'default'", type="str", example="func",
              index=True, read_only=True),
        Field(name="power_state", description="The UPF power state it is timed in, TABLE.STATE or OBJECT.STATE; empty for none",
              type="str", example="on", default=""),
        Field(name="sdc_files", description="The SDC files read into it, in order", type="str", example="top.sdc", is_list=True),
        Field(name="sdc_version", description="The last file's sdc_version (1.1 to 2.2; 2.2 when not set)", type="str",
              example="2.1", default="2.2"),
        Field(name="time_unit", description="SI value of one SDC time unit (set_units -time)", type="double", example=1e-12, default=1e-9),
        Field(name="capacitance_unit", description="SI value of one SDC capacitance unit (set_units -capacitance)", type="double",
              example=1e-15, default=1e-12),
        Field(name="resistance_unit", description="SI value of one SDC resistance unit (set_units -resistance)", type="double",
              example=1.0, default=1e3),
        Field(name="voltage_unit", description="SI value of one SDC voltage unit (set_units -voltage)", type="double", example=1e-3,
              default=1.0),
        Field(name="current_unit", description="SI value of one SDC current unit (set_units -current)", type="double", example=1e-6,
              default=1e-3),
        Field(name="power_unit", description="SI value of one SDC power unit (set_units -power)", type="double", example=1e-9,
              default=1e-3),
        Field(name="hierarchy_separator", description="Separator of hierarchical names in its SDC (set_hierarchy_separator)",
              type="str", example=".", default="/"),
        Field(name="current_design", description="The design its SDC was written for (current_design); unset until given",
              type="Design", is_optional=True),
        Field(name="current_instance", description="Instance SDC names are relative to (current_instance); empty for the top",
              type="str", example="u_core", default=""),
        Field(name="last_sequence", description="The sequence number of its newest constraint", type="int", example=3, default=0),
    ]
    for klass, list_name in CONSTRAINTS:
        fields.append(_children(list_name, klass.name, klass.description))
    return input_class(
        "StaMode",
        "A timing mode: the constraints of one SDC setup (plan §5.4). sta_read_sdc makes 'default' when needed; "
        "current_sta_mode scopes get_sta_<constraint>s and short tokens (sta_clock:CLK)",
        fields,
        has_current_access=True,
    )


def _override_enums():
    return [
        enum("StaArcKind", "What a delay is of", [
            ("CELL", "A cell, from one of its pins to another"),
            ("NET", "A net, from a driver to a load"),
        ]),
        enum("StaPathPart", "Which part of a path something is for", [
            ("BOTH", "Clock and data"),
            ("CLOCK", "The clock's way to a register"),
            ("DATA", "The data, from the clock pin that launches it on"),
        ]),
        enum("StaLibraryCheck", "A library check at a register's or a clock gate's pin", [
            ("SETUP", "Setup"),
            ("HOLD", "Hold"),
            ("RECOVERY", "Recovery"),
            ("REMOVAL", "Removal"),
            ("NOCHANGE_SETUP", "No-change: before the pulse"),
            ("NOCHANGE_HOLD", "No-change: after the pulse"),
        ]),
    ]


def _override_classes():
    """What the user gives in place of a calculated delay, transition or check
    (STA-053, plan §5.7.8), or adds to it."""
    def scenario(children):
        return Field(name="scenario", description="The scenario", type="StaScenario", parent=children)

    def pin(name, description):
        return Field(name=name, description=description, type="Pin", occurrence=True, is_optional=True, read_only=True)

    def port(name, description):
        return Field(name=name, description=description, type="Port", is_optional=True, read_only=True)

    add = Field(name="add", description="Added to the calculated value, after derates, instead of replacing it", type="bool",
                        example=True)
    min_max = Field(name="min_max", description="Which analysis it is for", type="StaMinMax", example="MAX", default="BOTH")
    return [
        input_class("StaDelayOverride", "The delay between two pins in a scenario, given instead of calculated", [
            scenario("delay_overrides"),
            Field(name="kind", description="Of a cell or of a net", type="StaArcKind", example="NET", read_only=True),
            pin("from", "The pin it starts at: a cell's input, or a net's driver"),
            port("from_port", "The top port it starts at, for a net"),
            pin("to", "The pin it ends at: a cell's output, or a net's load"),
            port("to_port", "The top port it ends at, for a net"),
            Field(name="rf", description="The transition at its end", type="StaRiseFall", example="RISE", default="BOTH"),
            min_max,
            add,
            Field(name="value", description="The delay, or what is added to it", type="time", example=2e-11),
        ]),
        input_class("StaTransitionOverride", "The transition time at a pin in a scenario, given instead of calculated", [
            scenario("transition_overrides"),
            pin("pin", "The pin"),
            port("port", "The top port"),
            Field(name="rf", description="The transition", type="StaRiseFall", example="RISE", default="BOTH"),
            min_max,
            Field(name="value", description="The transition time, measured between transition_lower_pct and transition_upper_pct", type="time",
                  example=2e-11),
        ]),
        input_class("StaCheckOverride", "The time a library check asks for in a scenario, given instead of looked up", [
            scenario("check_overrides"),
            Field(name="check", description="Which check", type="StaLibraryCheck", example="HOLD", read_only=True),
            pin("from", "The clock pin, or the pin it is checked against"),
            pin("to", "The data pin"),
            Field(name="rf", description="The data's transition", type="StaRiseFall", example="RISE", default="BOTH"),
            add,
            Field(name="value", description="The time, or what is added to it", type="time", example=2e-11),
        ]),
    ]


def _scenario_classes():
    """Corners and scenarios (STA-040, plan §5.5). Libraries and RC corners are
    named: neither is saved."""
    corner = input_class("StaCorner", "A PVT and extraction corner: the libraries and RC corners a scenario times with", [
        Field(name="name", description="Its name", type="str", example="slow", index=True, read_only=True),
        Field(name="library_names", description="Its libraries in link order (empty: every loaded library, in load order)", type="str",
              example="sta_ss", is_list=True),
        Field(name="early_library_names", description="Libraries for early (min) analysis, if they differ (empty: library_names)",
              type="str", example="sta_ff", is_list=True),
        Field(name="late_library_names", description="Libraries for late (max) analysis, if they differ (empty: library_names)",
              type="str", example="sta_ss", is_list=True),
        Field(name="process", description="Process factor", type="double", example=1.2, default=1.0),
        Field(name="voltage", description="Nominal voltage (unset: the libraries' own)", type="voltage", example=0.81, is_optional=True),
        Field(name="temperature", description="Temperature, Celsius", type="double", example=125.0, default=25.0),
        Field(name="rc_corner", description="The RcCorner for early and late analysis, by name (unset: the only one, if any)", type="str",
              example="cworst", is_optional=True),
        Field(name="rc_corner_early", description="The RcCorner for early analysis, by name, instead of rc_corner when late "
              "analysis uses another", type="str", example="cbest", is_optional=True),
        Field(name="rc_corner_late", description="The RcCorner for late analysis, by name (unset: rc_corner_early)", type="str",
              example="cworst", is_optional=True),
        _children("supply_voltages", "StaSupplyVoltage", "Its supply-net voltage overrides"),
        _children("voltage_exceptions", "StaVoltageException", "Cells that may have a library for another voltage than their supplies'"),
        _children("cell_variations", "StaCellVariation", "How much cells' delays vary, where their libraries don't say"),
        _children("depth_derates", "StaDepthDerate", "Derates by the depth and distance of a path, instead of the libraries'"),
    ])
    supply = input_class("StaSupplyVoltage", "A corner's voltage for one supply net", [
        Field(name="corner", description="The corner", type="StaCorner", parent="supply_voltages"),
        Field(name="name", description="The supply net, by name", type="str", example="VDDL", index=True, unique_per_parent=True,
              read_only=True),
        Field(name="voltage", description="Its voltage", type="voltage", example=0.72),
    ])
    exception = input_class("StaVoltageException", "Cells that a corner times with the library nearest to their supplies' voltages where none is "
                            "for them, such as third-party IP. Without one such a cell is an error", [
        Field(name="corner", description="The corner", type="StaCorner", parent="voltage_exceptions"),
        Field(name="cells", description="The library cells, by name, as Tcl globs", type="str", example="IP_*", is_list=True),
        Field(name="instances", description="The instances: cells, or blocks for every cell in them", type="Instance", is_list=True, occurrence=True),
    ])
    variation = input_class("StaCellVariation", "How much library cells' delays vary at a corner, for statistical timing: the standard "
                            "deviation as a fraction of the delay. A library's own LVF tables count instead where it has them", [
        Field(name="corner", description="The corner", type="StaCorner", parent="cell_variations"),
        Field(name="cells", description="The library cells, by name or by LIB/CELL, as Tcl globs (empty: every cell)", type="str",
              example="INV_*", is_list=True),
        Field(name="early_late", description="The delays it is for: early, late or both", type="StaEarlyLate", example="LATE", default="BOTH"),
        Field(name="rf", description="The output transitions it is for", type="StaRiseFall", example="RISE", default="BOTH"),
        Field(name="ratio", description="The standard deviation as a fraction of the delay, from 0 to 1", type="double", example=0.05),
    ])
    depth_derate = input_class("StaDepthDerate", "Derates at a corner that depend on how many cells a path goes through and how far apart they "
                               "are, for the option aocv_enabled. It counts instead of the library's own table for a cell", [
        Field(name="corner", description="The corner", type="StaCorner", parent="depth_derates"),
        Field(name="cells", description="The library cells, by name or by LIB/CELL, as Tcl globs (empty: every cell)", type="str",
              example="INV_*", is_list=True),
        Field(name="kind", description="Of cells or of nets", type="StaArcKind", example="NET", default="CELL"),
        Field(name="early_late", description="The delays it is for: early or late", type="StaEarlyLate", example="LATE"),
        Field(name="rf", description="The output transitions it is for", type="StaRiseFall", example="RISE", default="BOTH"),
        Field(name="part", description="The part of a path it is for", type="StaPathPart", example="DATA", default="BOTH"),
        Field(name="depths", description="Path depths, ascending (empty: the derate doesn't depend on it)", type="double", example=4.0, is_list=True),
        Field(name="distances", description="Path distances in microns, ascending (empty: the derate doesn't depend on it)", type="double",
              example=100.0, is_list=True),
        Field(name="values", description="The derates: for each depth, one for each distance", type="double", example=1.05, is_list=True),
    ])
    scenario = input_class("StaScenario", "A mode timed at a corner, with its analyses; current_sta_scenario is the one "
                           "computed properties read", [
        Field(name="name", description="Its name", type="str", example="func_slow", index=True, read_only=True),
        Field(name="mode", description="The mode", type="StaMode"),
        Field(name="corner", description="The corner", type="StaCorner"),
        Field(name="setup", description="Setup (max) analysis", type="bool", example=False, default=True),
        Field(name="hold", description="Hold (min) analysis", type="bool", example=False, default=True),
        Field(name="drv", description="Design-rule (transition, capacitance, fanout) checks", type="bool", example=False, default=True),
        Field(name="crosstalk", description="Crosstalk delay analysis", type="bool", example=True),
        Field(name="noise", description="Noise (glitch) analysis", type="bool", example=True),
        Field(name="active", description="Timed by sta_run", type="bool", example=False, default=True),
        _children("crosstalk_ignores", "StaCrosstalkIgnore", "Nets that don't disturb each other"),
        _children("delay_overrides", "StaDelayOverride", "Delays given instead of calculated"),
        _children("transition_overrides", "StaTransitionOverride", "Transition times given instead of calculated"),
        _children("check_overrides", "StaCheckOverride", "Setup, hold and other check times given instead of looked up"),
    ], has_current_access=True)
    exclusion = input_class("StaCrosstalkIgnore", "Nets whose switching a scenario's crosstalk leaves out: their coupling to the nets "
                            "counts as capacitance to ground", [
        Field(name="scenario", description="The scenario", type="StaScenario", parent="crosstalk_ignores"),
        Field(name="nets", description="The nets not disturbed", type="Net", is_list=True, occurrence=True),
        Field(name="neighbours", description="The nets that don't disturb them", type="Net", is_list=True, occurrence=True),
    ])
    return [corner, supply, exception, variation, depth_derate, scenario, exclusion]


# ---------------------------------------------------------------------------
# SPICE correlation setup (STA-080, plan §5.16.1)
# ---------------------------------------------------------------------------

def _spice_enums():
    return [
        enum("StaSpiceSimulator", "The simulator a SPICE setup runs", [
            ("NGSPICE", "ngspice"),
            ("XYCE", "Xyce"),
            ("HSPICE", "HSPICE"),
            ("SPECTRE", "Spectre"),
        ]),
    ]


def _spice_classes():
    def setup(children):
        return Field(name="setup", description="The setup", type="StaSpiceSetup", parent=children)

    return [
        input_class("StaSpiceSetup", "How SPICE correlation simulates: the simulator, the cells' netlists and the device models", [
            Field(name="name", description="Its name", type="str", example="nominal", index=True, read_only=True),
            Field(name="simulator", description="The simulator", type="StaSpiceSimulator", example="XYCE"),
            Field(name="command", description="The command that runs one deck, a Tcl list; %deck, %log and %dir stand for the deck, the "
                  "log and their directory (unset: the simulator's own, for ngspice and Xyce)", type="str",
                  example="ngspice -b -o %log %deck", is_optional=True),
            Field(name="cell_netlists", description="The files with a .subckt for each cell", type="str", example="cells.spice", is_list=True),
            Field(name="options", description="Lines added to every deck as they are, such as .option", type="str",
                  example=".option reltol=1e-4", is_list=True),
            Field(name="step", description="The transient analysis's time step", type="time", example=2e-12, default=1e-12),
            Field(name="time_limit", description="How long one simulation may run, in seconds of real time", type="double", example=60.0,
                  default=600.0),
            Field(name="pushout", description="How much later than with ample margin a register's output may switch when a constraint is "
                  "measured, as a fraction of that delay", type="double", example=0.05, default=0.1),
            Field(name="glitch_threshold", description="The largest glitch on a register's output that a hold or removal measurement "
                  "allows, as a fraction of the supply voltage", type="double", example=0.2, default=0.1),
            Field(name="resolution", description="How closely a constraint is measured", type="time", example=1e-12, default=0.5e-12),
            _children("models", "StaSpiceModel", "Its device model files"),
            _children("corners", "StaSpiceCorner", "What it does differently at a corner"),
            _children("supplies", "StaSpiceSupply", "The nodes its netlists have for supply nets"),
            _children("pin_maps", "StaSpicePinMap", "Cell pins its netlists name otherwise"),
        ]),
        input_class("StaSpiceModel", "A device model file of a SPICE setup", [
            setup("models"),
            Field(name="file", description="The file", type="str", example="models.lib"),
            Field(name="section", description="Its section, as .lib reads it (unset: the whole file, as .include does)", type="str",
                  example="tt", is_optional=True),
        ]),
        input_class("StaSpiceCorner", "What a SPICE setup does differently at a corner", [
            setup("corners"),
            Field(name="corner", description="The corner", type="StaCorner"),
            Field(name="section", description="The section read at this corner from each model file that has one (unset: the model's own)",
                  type="str", example="ss", is_optional=True),
            Field(name="temperature", description="Temperature, Celsius (unset: the corner's)", type="double", example=125.0,
                  is_optional=True),
        ]),
        input_class("StaSpiceSupply", "The node a SPICE setup's netlists have for a supply net", [
            setup("supplies"),
            Field(name="supply", description="The supply net, by name", type="str", example="VDD"),
            Field(name="node", description="The node", type="str", example="vdd"),
        ]),
        input_class("StaSpicePinMap", "A cell's pin that a SPICE setup's netlists name otherwise", [
            setup("pin_maps"),
            Field(name="cell", description="The library cell, by name", type="str", example="INV_X1"),
            Field(name="pin", description="Its Liberty pin or pg_pin", type="str", example="A"),
            Field(name="spice_pin", description="The .subckt's port", type="str", example="in"),
        ]),
    ]


# ---------------------------------------------------------------------------
# Voltage models (STA-134, plan §5.11.6): how well libraries interpolate
# between their voltages, as measured on them.
# ---------------------------------------------------------------------------

def _voltage_enums():
    return [
        enum("StaVoltageMethod", "How values are interpolated between libraries of two voltages", [
            ("LINEAR", "Along a straight line"),
            ("LOG", "Their logarithm along a straight line; as LINEAR where one of them isn't above 0"),
        ]),
        enum("StaVoltageModelSource", "What a voltage model's errors were measured against", [
            ("LEAVE_ONE_OUT", "Each library in turn, against those next to it in voltage"),
            ("SPICE", "Simulations at voltages between the libraries'"),
        ]),
    ]


def _voltage_classes():
    # What was measured stays as it was. Only the margins can be updated: raised, as the
    # update check has it.
    def measured(name, description, type, example, **extra):
        return Field(name=name, description=description, type=type, example=example, read_only=True, **extra)

    def errors(quantity, what, type="double", example=0.04, unit="as a fraction of the real value", **extra):
        def field(name, description):
            return measured(f"{quantity}_{name}", description, type, example, **extra)

        return [
            field("median", f"The median error of interpolated {what}, {unit}"),
            field("p95", "The error that 95 % of them stay below"),
            field("max", "The largest error"),
            measured(f"{quantity}_too_high", "The share of them that is above the real value", "double", 0.9, **extra),
        ]

    return [
        input_class("StaVoltageModel", "How well libraries that differ only in voltage interpolate between their voltages, as measured on them", [
            measured("library_names", "The libraries, the one with the lowest voltage first", type="str", example="slow_0p72", is_list=True),
            measured("library_files", "The file each was read from when the model was made", type="str", example="slow_0p72.lib", is_list=True),
            measured("library_hashes", "The SHA-256 of what each held then", type="str", example="9f86d081884c7d65", is_list=True),
            measured("rails", "The supplies in the libraries' voltage_map that have the voltage; none where the libraries have only a nom_voltage",
                  type="str", example="VDD", is_list=True),
            measured("voltage_min", "The lowest voltage it is for", type="voltage", example=0.72),
            measured("voltage_max", "The highest one", type="voltage", example=0.9),
            measured("max_gap", "The furthest that two libraries may be apart to interpolate between them", type="voltage", example=0.18),
            measured("method", "How to interpolate delays and transition times", type="StaVoltageMethod", example="LOG"),
            measured("source", "What the errors were measured against", type="StaVoltageModelSource", example="SPICE"),
            measured("run_directory", "With SPICE, the directory of its decks and results", type="str", example="/work/voltages"),
            measured("made_by", "The command that measured them", type="str", example="sta_analyze_voltage_scaling -libraries {a b c}"),
            *errors("delay", "delays"),
            *errors("slew", "transition times"),
            *errors("constraint", "setup, hold and other constraint times", type="time", example=5e-12, unit="as a time (unset: none was measured)",
                    is_optional=True),
            *errors("capacitance", "pin capacitances", unit="as a fraction of the real value (unset: none was measured)", is_optional=True),
            Field(name="early_margin", description="How much earlier interpolated delays and transition times are taken for early analysis, as a fraction",
                  type="double", example=0.04),
            Field(name="late_margin", description="How much later they are for late analysis", type="double", example=0.01),
            measured("cells", "How many cells were measured", type="int", example=34),
            measured("points", "How many values were compared", type="int", example=38612),
        ], tcl_create=False),
    ]


def _result_enums():
    clock_checks = [
        ("HIGH_PULSE_WIDTH", "How long the clock stays high"),
        ("LOW_PULSE_WIDTH", "How long the clock stays low"),
        ("PERIOD", "How long until its next edge alike"),
        ("SKEW", "How long after another pin of the cell it gets there: at most"),
    ]
    return [
        enum("StaPathCheck", "Which checks: setup, with recovery, or hold, with removal", [
            ("SETUP", "The latest arrivals against setup, recovery and maximum delays"),
            ("HOLD", "The earliest arrivals against hold, removal and minimum delays"),
        ], persistent=False),
        enum("StaSummaryCheck", "Which checks a summary is of", [
            ("SETUP", "As StaPathCheck's"),
            ("HOLD", "As StaPathCheck's"),
            *clock_checks,
        ], persistent=False),
        enum("StaClockCheckKind", "What a clock is checked for at a pin", clock_checks, persistent=False),
        enum("StaClockLimit", "What the limit of a clock check was set on", [
            ("LIBRARY", "The pin, in its library"),
            ("DESIGN", "The design"),
            ("CLOCK", "The clock"),
            ("CELL", "The pin's cell"),
            ("PIN", "The pin"),
        ], persistent=False),
        enum("StaCheckKind", "What a timing path is checked for at its end", [
            ("SETUP", "A register's or latch's setup time"),
            ("HOLD", "A register's or latch's hold time"),
            ("RECOVERY", "An asynchronous set or reset that ends before the clock"),
            ("REMOVAL", "An asynchronous set or reset that ends after the clock"),
            ("CLOCK_GATING_SETUP", "A clock gate's enable before the clock"),
            ("CLOCK_GATING_HOLD", "A clock gate's enable after the clock"),
            ("DATA_SETUP", "Data before other data"),
            ("DATA_HOLD", "Data after other data"),
            ("NOCHANGE_SETUP", "Data that settles before the clock's pulse"),
            ("NOCHANGE_HOLD", "Data that holds until after the clock's pulse"),
            ("OUTPUT_SETUP", "An output's maximum delay"),
            ("OUTPUT_HOLD", "An output's minimum delay"),
        ], persistent=False),
        enum("StaPathStart", "How a timing path starts", [
            ("REGISTER", "At a register's or latch's clock pin"),
            ("INPUT", "At an input, or wherever set_input_delay is"),
            ("CLOCK", "With a clock that is used as data"),
            ("LATCH", "At a latch, with data that came while it was open"),
        ], persistent=False),
        enum("StaGlitchType", "The level a net has, and where the glitch goes from it", [
            ("LOW_UP", "Up from ground"),
            ("HIGH_DOWN", "Down from the supply"),
            ("HIGH_UP", "Above the supply"),
            ("LOW_DOWN", "Below ground"),
        ], persistent=False),
        enum("StaGlitchLimit", "Where the highest glitch a receiver bears is from", [
            ("LIBRARY_TABLE", "Its cell's noise immunity tables"),
            ("LIBRARY_CURVE", "Its pin's hyperbolic noise curve"),
            ("GLITCH_MIN_HEIGHT", "The option glitch_min_height"),
        ], persistent=False),
        enum("StaCorrelationQuantity", "What a SPICE deck measures", [
            ("DELAY", "From one pin to the next"),
            ("SLEW", "The transition time at a pin, between its library's thresholds"),
            ("ARRIVAL", "From the deck's first pin to one after it"),
            ("MARGIN", "A setup, hold, recovery or removal time"),
            ("CROSSTALK", "What a net's neighbours add to the delay to a pin; negative for less"),
            ("GLITCH_HEIGHT", "The height of a glitch, a voltage"),
            ("GLITCH_WIDTH", "How long a glitch is above half its height"),
        ], persistent=False),
        enum("StaViolationKind", "What a violation fails", [
            ("SETUP", "As StaCheckKind's, with OUTPUT_SETUP's"),
            ("RECOVERY", "As StaCheckKind's"),
            ("CLOCK_GATING_SETUP", "As StaCheckKind's"),
            ("DATA_SETUP", "As StaCheckKind's"),
            ("NOCHANGE_SETUP", "As StaCheckKind's"),
            ("HOLD", "As StaCheckKind's, with OUTPUT_HOLD's"),
            ("REMOVAL", "As StaCheckKind's"),
            ("CLOCK_GATING_HOLD", "As StaCheckKind's"),
            ("DATA_HOLD", "As StaCheckKind's"),
            ("NOCHANGE_HOLD", "As StaCheckKind's"),
            ("HIGH_PULSE_WIDTH", "How long a clock stays high"),
            ("LOW_PULSE_WIDTH", "How long a clock stays low"),
            ("PERIOD", "How long until a clock's next edge alike"),
            ("SKEW", "How long after another pin of the cell a clock gets there"),
            ("MAX_TRANSITION", "The slowest transition"),
            ("MAX_CAPACITANCE", "The largest load"),
            ("MIN_CAPACITANCE", "The smallest load"),
            ("MAX_FANOUT", "The largest fanout"),
            ("GLITCH_LOW_UP", "As StaGlitchType's LOW_UP"),
            ("GLITCH_HIGH_DOWN", "As StaGlitchType's HIGH_DOWN"),
            ("GLITCH_HIGH_UP", "As StaGlitchType's HIGH_UP"),
            ("GLITCH_LOW_DOWN", "As StaGlitchType's LOW_DOWN"),
        ], persistent=False),
        enum("StaMessageSeverity", "How serious a message is", [
            ("INFO", "It says what was done"),
            ("WARNING", "Results may not be what is wanted"),
            ("ERROR", "Something couldn't be done"),
        ], persistent=False),
    ]


def _result_classes():
    def ref(name, type, description, **extra):
        return Field(name=name, description=description, type=type, is_optional=True, **extra)

    def text(name, example, description, **extra):
        return Field(name=name, description=description, type="str", example=example, **extra)

    def time(name, description, **extra):
        return Field(name=name, description=description, type="time", example=1.5e-10, **extra)

    def flag(name, description):
        return Field(name=name, description=description, type="bool", example=True)

    def number(name, description, example=3, **extra):
        return Field(name=name, description=description, type="int", example=example, **extra)

    def rf(name, description):
        return Field(name=name, description=description, type="StaRiseFall", example="FALL")

    scenario = ref("scenario", "StaScenario", "Its scenario")
    snapshot = result_class("StaSnapshot", "What one sta_run found: a record of the timing then", [
        text("name", "update_3", "Its name: update_ and its number", index=True),
        number("number", "Its place among the snapshots: a later one has a higher number"),
        text("command", "sta_run -count 5", "The command that made it"),
        ref("design", "Design", "The design that was timed"),
        number("timing_version", "Which state of the design and its constraints it is of: a number that grows with every change"),
        Field(name="scenarios", description="The scenarios timed", type="StaScenario", is_list=True),
        flag("setup", "Whether it was asked for setup paths"),
        flag("hold", "Whether it was asked for hold paths"),
        flag("pulse_width", "Whether the clocks' pulse widths were checked"),
        flag("period", "Whether the clocks' minimum periods were checked"),
        flag("skew", "Whether the skews between two clock pins of a cell were checked"),
        number("unchecked_clock_pins", "How many pins have such a limit that no clock was checked against in some scenario, because its pulse isn't known"),
        number("count", "The most paths and clock checks it has for each scenario, kind of check and path group; 0 for none"),
        number("per_endpoint", "The most of those to one endpoint"),
        Field(name="groups", description="The only path groups its paths are from (empty: all)", type="str", example="clk", is_list=True),
        time("slack_below", "Its paths' slack is below this (unset: any)", is_optional=True),
        flag("distinct_routes", "Of paths over the same pins, it has only the worst"),
        Field(name="path_recalc", description="Which of its paths were timed again on their own", type="StaPathRecalc", example="LISTED"),
        flag("keep", "Not deleted by later updates, whatever the option result_retention says"),
        _children("summaries", "StaSummary", "The slack of each scenario, check and path group"),
        _children("paths", "StaPath", "Its paths: by scenario, setup before hold, by path group, the worst first"),
        _children("clock_checks", "StaClockCheck", "Its checks of the clocks' pulses, periods and skews: by scenario, by kind, by clock, the worst first"),
        Field(name="glitch_scenarios", description="The scenarios whose glitches were worked out", type="StaScenario", is_list=True),
        _children("glitches", "StaGlitch", "The glitches that are higher than their receivers bear: by scenario, the least slack first"),
        number("max_violations", "The most violations it has for each scenario and kind"),
        _children("violations", "StaViolation", "Everything that fails: by scenario, by kind, the least slack first"),
    ], tcl_update=True)
    for field in snapshot.fields:
        if field.name != "keep" and not field.is_child:
            field.read_only = True

    summary = result_class("StaSummary", "The slack in one path group of a scenario, for setup, for hold or for one kind of clock check", [
        Field(name="snapshot", description="The snapshot it is in", type="StaSnapshot", parent="summaries"),
        scenario,
        text("group", "clk", "The path group"),
        Field(name="check", description="Which checks", type="StaSummaryCheck", example="HOLD"),
        time("worst_slack", "The worst slack, positive when every endpoint passes"),
        time("total_negative_slack", "The sum of the endpoints' negative slacks"),
        number("failing_endpoints", "How many endpoints have negative slack"),
        number("endpoints", "How many endpoints the group has; for a clock check, how many pins, each in the group of its worst clock"),
    ], tcl_plural="sta_summaries")

    def end(name, what):
        return [
            text(name, "u1/r1/CK", f"The name of the pin or port where it {what}s"),
            ref(f"{name}_pin", "Pin", f"The pin where it {what}s", occurrence=True),
            ref(f"{name}_port", "Port", f"The port where it {what}s"),
            rf(f"{name}_rf", f"The transition where it {what}s"),
        ]

    def clock(name, what):
        return [
            text(f"{name}_clock", "clk", f"The {what} clock's name; empty for none"),
            rf(f"{name}_clock_rf", "Which of its edges"),
        ]

    def origin(name, what):
        return [
            time(f"{name}_clock_source_latency", f"The {what} clock's source latency"),
            flag(f"{name}_clock_propagated", f"Whether delays count in the {what} clock's network; else it is ideal"),
            time(f"{name}_clock_master_latency", f"The source latency of the clock that the {what} clock is generated from"),
        ]

    path = result_class("StaPath", "One path of a snapshot and its slack", [
        Field(name="snapshot", description="The snapshot it is in", type="StaSnapshot", parent="paths"),
        scenario,
        text("group", "clk", "Its path group"),
        Field(name="check", description="SETUP or HOLD", type="StaPathCheck", example="HOLD"),
        Field(name="check_kind", description="What it is checked for", type="StaCheckKind", example="RECOVERY"),
        time("slack", "Its slack"),
        time("graph_slack", "The slack it had before it was timed again on its own (unset: it wasn't, see the option path_recalc)", is_optional=True),
        time("arrival", "When data arrives at its end, after the launching edge"),
        time("required", "When it has to be there: the latest for setup, the earliest for hold; after the launching edge"),
        *end("start", "start"),
        Field(name="start_type", description="How it starts", type="StaPathStart", example="INPUT"),
        *end("end", "end"),
        *clock("start", "launching"),
        time("start_clock_time", "The launching edge's time"),
        time("start_clock_arrival", "The launching clock's arrival at the start, after its edge"),
        *clock("end", "capturing"),
        time("end_clock_period", "The capturing clock's period"),
        time("end_clock_arrival", "The capturing clock's arrival at the end, after its edge; of a data check, when the other data arrives"),
        time("available", "The time from the launching edge to the capturing one, or what set_max_delay or set_min_delay gives"),
        flag("by_delay_exception", "Whether a set_max_delay or set_min_delay gives that time"),
        ref("delay_exception", "StaException", "That set_max_delay or set_min_delay"),
        flag("ignores_clock_latency", "Whether that has -ignore_clock_latency"),
        time("input_delay", "The set_input_delay at its start"),
        time("uncertainty", "The clock uncertainty taken from the slack"),
        time("shared_clock_credit", "The clock reconvergence pessimism given back"),
        time("check_value", "The library's setup or hold time, or the set_output_delay"),
        Field(name="check_derate", description="The derate in check_value", type="double", example=1.1, default=1.0),
        flag("library_check", "Whether check_value is a library's"),
        flag("check_overridden", "Whether a StaCheckOverride gave check_value or added to it"),
        Field(name="sigmas", description="With statistical timing, how many standard deviations worse than its mean the slack is; else 0",
              type="double", example=3.0),
        time("slack_sigma", "The slack's standard deviation"),
        time("arrival_sigma", "The standard deviation of arrival"),
        time("end_clock_sigma", "That of end_clock_arrival"),
        time("check_sigma", "That of check_value"),
        time("shared_clock_sigma", "The part of these that both clocks share, and slack_sigma leaves out"),
        time("slack_skewness", "With lvf_moments, the slack's skewness as Liberty gives it: the cube root of the third central moment. "
             "Negative: its longer tail is towards less slack"),
        time("arrival_skewness", "That of arrival"),
        time("borrowed", "How long after the latch at its end opened the data came"),
        time("latch_opens", "When that latch opens, after the launching edge (unset: not a latch)", is_optional=True),
        time("borrow_limit", "The set_max_time_borrow there", is_optional=True),
        time("borrow_limit_cost", "By how much that makes the data required earlier"),
        time("borrowed_before", "How long after the latch at its start opened the data came there"),
        text("against", "u2/D", "Of a data check, the name of the pin with the other data"),
        rf("against_rf", "The other data's transition"),
        *origin("start", "launching"),
        *origin("end", "capturing"),
        _children("steps", "StaPathStep", "Its pins, from start to end"),
        _children("start_clock_steps", "StaPathStep", "The launching clock's way to the start"),
        _children("end_clock_steps", "StaPathStep", "The capturing clock's way to the end"),
        _children("start_master_steps", "StaPathStep", "The way to a generated launching clock's source from its master's"),
        _children("end_master_steps", "StaPathStep", "The way to a generated capturing clock's source from its master's"),
    ])

    clock_check = result_class("StaClockCheck", "A clock's pulse width or period at a pin, or its skew between two pins of a cell, against its limit", [
        Field(name="snapshot", description="The snapshot it is in", type="StaSnapshot", parent="clock_checks"),
        scenario,
        text("group", "clk", "Its path group: the clock's"),
        Field(name="kind", description="What is checked", type="StaClockCheckKind", example="PERIOD"),
        time("slack", "Its slack"),
        text("clock", "clk", "The clock's name"),
        time("clock_period", "The clock's period"),
        *end("start", "start"),
        *end("end", "end"),
        rf("start_clock_rf", "The clock's edge at its source that it starts with"),
        rf("end_clock_rf", "The clock's edge at its source that it ends with"),
        time("between_edges", "The time between those two edges at the clock's source"),
        time("start_clock_arrival", "When the first gets to the start, after it; 0 for a period"),
        time("end_clock_arrival", "When the second gets to the end, after it; 0 for a period"),
        time("shared_clock_credit", "The clock reconvergence pessimism given back"),
        time("jitter", "The set_clock_jitter taken from the slack"),
        time("variation", "What statistical timing takes from the slack for how much the clock's delays vary"),
        time("limit", "The shortest pulse or period, or the largest skew"),
        Field(name="limit_from", description="What the limit was set on", type="StaClockLimit", example="CELL"),
        text("limit_cell", "u1", "The cell the limit was set on; empty for anything else"),
        *origin("start", "first edge's"),
        *origin("end", "second edge's"),
        _children("start_clock_steps", "StaPathStep", "The first edge's way to the start; none for a period"),
        _children("end_clock_steps", "StaPathStep", "The second edge's way to the end; none for a period"),
        _children("start_master_steps", "StaPathStep", "The first edge's way to a generated clock's source from its master's"),
        _children("end_master_steps", "StaPathStep", "The second edge's way to a generated clock's source from its master's"),
    ], tcl_plural="sta_clock_checks")

    def owner(name, children, description, type="StaPath"):
        return Field(name=name, description=description, type=type, parent=children, owner=True)

    point = result_class("StaPathStep", "One pin on a timing path, or on the way of a clock to it", [
        owner("path", "steps", "The path it is on"),
        owner("start_clock_of", "start_clock_steps", "The path whose launching clock's way it is on"),
        owner("end_clock_of", "end_clock_steps", "The path whose capturing clock's way it is on"),
        owner("start_master_of", "start_master_steps", "The path whose launching clock's master's way it is on"),
        owner("end_master_of", "end_master_steps", "The path whose capturing clock's master's way it is on"),
        owner("check_start_clock_of", "start_clock_steps", "The clock check whose first edge's way it is on", "StaClockCheck"),
        owner("check_end_clock_of", "end_clock_steps", "The clock check whose second edge's way it is on", "StaClockCheck"),
        owner("check_start_master_of", "start_master_steps", "The clock check whose first edge's master's way it is on", "StaClockCheck"),
        owner("check_end_master_of", "end_master_steps", "The clock check whose second edge's master's way it is on", "StaClockCheck"),
        text("name", "u1/A", "The name of the pin or port"),
        ref("pin", "Pin", "The pin", occurrence=True),
        ref("port", "Port", "The port"),
        ref("net", "Net", "The net it is on", occurrence=True),
        text("net_name", "n1", "That net's name"),
        text("cell", "INV_X1", "The library cell the pin is on; empty for a port"),
        rf("rf", "The transition"),
        time("arrival", "When it arrives, after the launching edge"),
        time("delay", "The delay from the point before, with its derate"),
        flag("through_cell", "Whether that is a cell's delay; else it is a net's"),
        Field(name="derate", description="The derate in delay", type="double", example=1.1, default=1.0),
        time("arrival_sigma", "With statistical timing, the standard deviation of arrival"),
        time("delay_sigma", "That of delay"),
        time("crosstalk", "The part of delay that is crosstalk"),
        time("ideal_latency", "The part of delay that is an ideal clock network's latency"),
        flag("parasitics", "Whether delay is over a net with parasitics"),
        flag("overridden", "Whether a StaDelayOverride gave delay or added to it"),
        time("slew", "The transition time there, between the thresholds of the options transition_lower_pct and transition_upper_pct"),
        Field(name="capacitance", description="What the pin drives, wire and pins (unset: it drives no net)", type="capacitance",
              example=2e-15, is_optional=True),
        number("fanout", "How many pins the net it drives goes to"),
        Field(name="delay_calculation", description="How delay was worked out, after sta_run -delay_calculation (unset: a way's first step, and an ideal clock network)",
              type="StaDelayCalculation", is_child=True, is_optional=True),
    ])

    def farads(name, description):
        return Field(name=name, description=description, type="capacitance", example=2e-15)

    def ohms(name, description):
        return Field(name=name, description=description, type="resistance", example=1200.0)

    calculation = result_class("StaDelayCalculation", "How the delay from one step of a path to the next was worked out", [
        Field(name="step", description="The step the delay is to", type="StaPathStep", parent="delay_calculation"),
        rf("from_rf", "The transition at the step before"),
        time("input_slew", "The transition time there, as a step's slew"),
        time("delay", "The delay, before derates and what an override adds"),
        time("slew", "The transition time it gives at this step"),
        text("arc", "rising_edge", "Of a cell's delay, the timing type of its arc in the library; empty for a net's"),
        text("when", "!B", "That arc's condition"),
        farads("load", "Of a cell's delay, all the capacitance it drives; 0 for a net's, as the next ones"),
        farads("load_near", "The part of it before wire_resistance"),
        farads("load_far", "The part of it behind wire_resistance"),
        ohms("wire_resistance", "The resistance between them; 0 for a net timed without"),
        farads("delay_capacitance", "The one capacitance the delay was looked up at"),
        farads("slew_capacitance", "The one the transition time was looked up at"),
        number("delay_passes", "How many passes it took to find the first; 0 without wire resistance"),
        number("slew_passes", "How many it took to find the second"),
        flag("settled", "Whether both settled; if not, the last pass counts"),
        flag("extrapolated", "Whether a table was read outside its range"),
        ohms("driver_resistance", "The resistance the cell drives like"),
        time("mean_shift", "With lvf_moments, how much later the library says a delay's mean is than the delay in its tables; delay has it"),
        time("elmore", "Of a net's delay, its Elmore delay (unset: no wire resistance)", is_optional=True),
        text("wire_response", "one pole", "How the wire was modelled from its moments; empty without wire resistance"),
        time("crosstalk_delay", "The part of delay that is crosstalk"),
        time("crosstalk_slew", "The part of slew that is crosstalk"),
        _children("neighbours", "StaDelayNeighbour", "The nets whose switching disturbs it, the one with the most noise first"),
    ])
    delay_neighbour = result_class("StaDelayNeighbour", "A net whose switching disturbs a delay", [
        Field(name="calculation", description="The delay's calculation", type="StaDelayCalculation", parent="neighbours"),
        ref("net", "Net", "The net (unset: the unknown ones or the small ones, all together)", occurrence=True),
        text("net_name", "n2", "That net's name"),
        Field(name="net_count", description="How many nets it is: 1, or all the small ones (0: the unknown ones)", type="int", example=1),
        farads("coupling", "Its coupling capacitance to the disturbed net"),
        Field(name="noise", description="The height of its noise alone, as a fraction of the disturbed net's swing; of small ones, of as many as count", type="double", example=0.12),
        time("start", "When it starts to switch for the worst delay, after the net's driver does (unset: never during this transition)", is_optional=True),
    ])

    def volts(name, description, **extra):
        return Field(name=name, description=description, type="voltage", example=0.25, **extra)

    glitch = result_class("StaGlitch", "A glitch that neighbouring nets make on a net that doesn't switch, higher than a receiver bears", [
        Field(name="snapshot", description="The snapshot it is in", type="StaSnapshot", parent="glitches"),
        scenario,
        Field(name="type", description="The level the net has, and where the glitch goes from it", type="StaGlitchType", example="HIGH_DOWN"),
        ref("net", "Net", "The net", occurrence=True),
        text("net_name", "n1", "That net's name"),
        text("receiver", "u2/A", "The name of the pin or port that receives it"),
        ref("receiver_pin", "Pin", "That pin", occurrence=True),
        ref("receiver_port", "Port", "That port"),
        volts("slack", "Its limit less its height: negative"),
        volts("height", "Its height at the receiver, from the net's level"),
        volts("limit", "The highest one the receiver bears at that width"),
        Field(name="limit_from", description="Where the limit is from", type="StaGlitchLimit", example="LIBRARY_CURVE"),
        text("reaches", "r1/D", "The first pin or port it gets to where it may do harm, or beyond which it can't be followed (empty: glitches weren't followed)"),
        time("width", "How long it is above half its height"),
        Field(name="holding_resistance", description="The resistance the net's driver holds it through", type="resistance", example=1200.0),
        _children("neighbours", "StaNeighbour", "The nets that make it, the one that adds most first"),
    ], tcl_plural="sta_glitches")

    neighbour = result_class("StaNeighbour", "A net that has a part in a glitch", [
        Field(name="glitch", description="The glitch", type="StaGlitch", parent="neighbours"),
        ref("net", "Net", "The net", occurrence=True),
        text("net_name", "n2", "That net's name"),
        volts("adds", "What it adds to the glitch's height"),
        volts("alone", "The height of its noise alone"),
        Field(name="coupling", description="Its coupling capacitance to the glitch's net", type="capacitance", example=2e-15),
    ])

    def amount(name, description, **extra):
        return Field(name=name, description=description, type="double", example=0.25, **extra)

    violation = result_class("StaViolation", "One check that fails in a scenario, at its endpoint, pin or receiver", [
        Field(name="snapshot", description="The snapshot it is in", type="StaSnapshot", parent="violations"),
        scenario,
        Field(name="kind", description="What fails", type="StaViolationKind", example="MAX_FANOUT"),
        text("name", "r1/D", "The name of the pin or port where it fails"),
        ref("pin", "Pin", "That pin", occurrence=True),
        ref("port", "Port", "That port"),
        ref("net", "Net", "The net it is on", occurrence=True),
        text("net_name", "n1", "That net's name"),
        amount("slack", "Its slack, in unit: negative"),
        amount("actual", "What there is, in unit (unset: a path's check)", is_optional=True),
        amount("limit", "What it has to keep to, in unit (unset: a path's check)", is_optional=True),
        text("unit", "ns", "The unit of these three: the session's when it was stored; empty for a fanout"),
        ref("path", "StaPath", "The worst path to it, where the snapshot has that"),
        ref("clock_check", "StaClockCheck", "The clock's check, where the snapshot has that"),
        ref("glitch", "StaGlitch", "The glitch"),
    ])

    run = result_class("StaCorrelationRun", "What the SPICE decks of one directory measured, beside STA's values", [
        text("name", "decks_1", "Its name: decks_ and a number", index=True),
        text("directory", "/work/decks", "The decks' directory"),
        text("setup", "nominal", "The name of the SPICE setup they were made with"),
        number("decks", "How many decks were simulated"),
        number("missing", "How many decks couldn't be made: the manifest says why"),
        _children("results", "StaCorrelationResult", "One for each value a deck measures, in the manifest's order"),
    ])

    result = result_class("StaCorrelationResult", "One value from SPICE and from STA", [
        Field(name="run", description="The run it is in", type="StaCorrelationRun", parent="results"),
        text("deck", "p1_path.sp", "The deck's file"),
        text("measure", "d_1", "The value's name in the deck"),
        Field(name="quantity", description="What it is", type="StaCorrelationQuantity", example="SLEW"),
        text("scenario_name", "func_slow", "The name of the deck's scenario; empty for a library cell on its own"),
        ref("path", "StaPath", "The stored path the deck is of (unset: none matches it, or it was deleted)"),
        ref("glitch", "StaGlitch", "The stored glitch the deck is of (unset: likewise)"),
        text("from_name", "u1/A", "The pin it is measured from"),
        rf("from_rf", "The transition there"),
        text("to_name", "u1/Z", "The pin it is measured to"),
        rf("to_rf", "The transition there"),
        time("sta_value", "STA's value, without derates, and without crosstalk but in decks of it (unset: a GLITCH_HEIGHT)", is_optional=True),
        time("spice_value", "The simulator's (unset: it has none)", is_optional=True),
        time("error", "STA's value less the simulator's", is_optional=True),
        volts("sta_voltage", "For a GLITCH_HEIGHT, STA's value", is_optional=True),
        volts("spice_voltage", "The simulator's", is_optional=True),
        volts("voltage_error", "STA's less the simulator's", is_optional=True),
        Field(name="relative_error", description="That as a fraction of the simulator's value (unset for a margin, which may be near 0)",
              type="double", example=0.04, is_optional=True),
        time("slack", "For a margin, the path's slack with the simulator's value in place of the library's", is_optional=True),
        text("library_name", "sta_tt", "Of a library cell on its own (sta_run_spice_library_check), its library; empty for a path's, as the next two"),
        text("library_above", "sta_tt_1v0", "Of one simulated between the voltages of two libraries, the one of the higher; library_name is the other"),
        volts("voltage", "That voltage", is_optional=True),
        text("cell_name", "NAND2_X1", "The cell"),
        text("condition", "!B", "The arc's when, empty for none"),
        time("input_slew", "The input's transition time as the table has it; for a margin the checked pin's", is_optional=True),
        time("related_slew", "For a margin, that of the clock or other related pin", is_optional=True),
        Field(name="load", description="The load on the cell's output", type="capacitance", example=2e-15, is_optional=True),
        text("message", "no measurement", "Why there is no value"),
    ])

    message = result_class("StaMessage", "One kind of message that STA's commands gave, by its id", [
        text("name", "STA-DLY-002", "Its id", index=True),
        Field(name="severity", description="How serious it is", type="StaMessageSeverity", example="WARNING"),
        number("count", "How often it was given, printed or not"),
        number("printed", "How often it was printed"),
        text("first_text", "3 of 18 nets have no RC", "What the first one says"),
        text("first_source", "top.sdc:12", "The file and line the first one is about; empty for none"),
        flag("muted", "Whether sta_mute stops it from being printed"),
        number("limit", "How often it is printed at most", example=100),
    ])
    return [snapshot, summary, path, clock_check, point, calculation, delay_neighbour, glitch, neighbour, violation, run, result, message]


def _children(name, type, description):
    return Field(name=name, description=description, type=type, is_list=True, is_child=True)


def extend(schema):
    _clock_classes()
    _io_classes()
    _exception_classes()
    _condition_classes()
    classes = (_analysis_enums() + [_analysis()] + _constraint_enums() + [_mode()] + [klass for klass, _ in CONSTRAINTS] + EXTRA_INPUTS
               + _override_enums() + _scenario_classes() + _override_classes() + _spice_enums() + _spice_classes() + _voltage_enums() + _voltage_classes()
               + _result_enums() + _result_classes())
    errors = check_kinds(classes)
    if errors:
        raise ValueError("sta schema: " + "; ".join(errors))
    schema.classes.extend(classes)
