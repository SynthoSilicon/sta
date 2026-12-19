"""sta's database classes, merged into Layout Engine's schema at build time.

Plan §3.5 is the catalogue; docs/OBJECTS.md documents every class and field.

Every class is made through one of the kind helpers below (plan §3.5.1),
which decide whether it is saved in .led files and recorded for undo:

- input_class:    what the user sets up (options, corners, modes, scenarios,
                  constraints, power intent, annotations, SPICE setups).
                  Saved, undoable.
- imported_class: data read from files that are read again in each session
                  (Liberty libraries). Session-only, never in undo history.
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
        # Results are only made by sta_update_timing and friends, imported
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
            ("NLDM", "Non-linear delay model tables"),
            ("CCS", "Composite current source models, where the library has them"),
        ]),
        enum("StaWireDelayModel", "How wire delays are calculated", [
            ("TWO_POLE", "Two-pole (D2M-style) delay and slew"),
            ("ELMORE", "Elmore delay (one pole)"),
        ]),
        enum("StaCrprMode", "Which clock edges clock reconvergence pessimism removal compares", [
            ("SAME_TRANSITION", "Only when launch and capture share the transition at the common pin"),
            ("ANY", "Either transition; the smaller credit is taken"),
        ]),
        enum("StaPbaMode", "Path-based analysis", [
            ("NONE", "Graph-based timing only"),
            ("PATH", "Re-time the reported paths"),
            ("EXHAUSTIVE", "Re-time until the worst path of each endpoint is found"),
        ]),
        enum("StaPathDelayType", "Which checks sta_update_timing reports by default", [
            ("MIN_MAX", "Setup and hold"),
            ("MIN", "Hold"),
            ("MAX", "Setup"),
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
            description="The design being timed (set by sta_link -top; unset: the current Layout's Design, else the current Schematic's)",
            type="Design",
            is_optional=True,
        ),
        o("link_allow_black_boxes", "bool", False, True,
          "Link placeholder instances (no design) as black boxes instead of failing (sta_link -allow_black_boxes)"),
        # Delay calculation (§5.7)
        o("delay_calc_model", "StaDelayCalcModel", "NLDM", "CCS", "Cell delay model"),
        o("wire_delay_model", "StaWireDelayModel", "TWO_POLE", "ELMORE", "Wire delay model"),
        o("table_extrapolation_warn", "double", 0.25, 0.5,
          "Warn when a table lookup extrapolates beyond its axis by more than this fraction of the axis range"),
        o("coupling_cap_factor", "double", 1.0, 2.0,
          "Multiplies coupling capacitance grounded for delay calculation when crosstalk analysis is off"),
        o("timing_disable_tristate_arcs", "bool", False, True, "Ignore three-state enable and disable arcs"),
        o("liberty_k_factor_scaling", "bool", False, True,
          "Scale library values by their k-factors when a corner's conditions differ from the library's"),
        # Clocks and checks (§5.8)
        o("clock_lcm_limit", "int", 1000, 500,
          "Most edges expanded to find a common period of two clocks; beyond it the nearest edges are used"),
        o("latch_max_iterations", "int", 10, 20, "Most passes of time borrowing through latch loops"),
        o("timing_report_unconstrained", "bool", False, True, "Report unconstrained paths"),
        # CRPR (§5.8.8)
        o("crpr_enabled", "bool", True, False, "Remove clock reconvergence pessimism"),
        o("crpr_mode", "StaCrprMode", "SAME_TRANSITION", "ANY", "Which transitions CRPR credits"),
        o("crpr_refine_threshold", "time", 0.0, 1e-10, "Refine CRPR exactly for endpoints with slack below this"),
        # Variation (§5.9)
        o("aocv_enabled", "bool", False, True, "Apply AOCV derates"),
        o("aocv_default_distance", "double", 0.0, 100.0,
          "AOCV distance in microns when there is no placement (0: the table's first distance)"),
        o("pocv_enabled", "bool", False, True, "Statistical (POCV/LVF) timing"),
        o("pocv_sigma", "double", 3.0, 4.0, "How many standard deviations statistical slack is taken at"),
        o("pocv_slew_variation", "bool", False, True, "Use the variation of transitions as well as of delays"),
        o("lvf_moments", "bool", False, True, "Use LVF mean shift and skewness"),
        o("pba_mode", "StaPbaMode", "NONE", "PATH", "Path-based analysis"),
        o("pba_max_paths_per_endpoint", "int", 10000, 100,
          "Most paths exhaustive path-based analysis re-times per endpoint"),
        # Signal integrity (§5.10)
        o("si_enabled", "bool", False, True, "Crosstalk delta delay and slew"),
        o("si_max_iterations", "int", 2, 3, "Most passes of timing windows and crosstalk deltas"),
        o("si_min_coupling_ratio", "double", 0.03, 0.1,
          "Ignore an aggressor whose coupling is less than this fraction of the victim's total capacitance"),
        o("si_max_aggressors", "int", 10, 5, "Most aggressors kept per victim net"),
        o("si_infinite_windows", "bool", False, True, "Treat every aggressor as switching at any time"),
        o("si_noise_enabled", "bool", False, True, "Glitch analysis"),
        o("si_noise_threshold", "double", 0.3, 0.4,
          "Glitch height, as a fraction of the supply, reported when a receiver has no noise immunity data"),
        # Multi-voltage (§5.11.4)
        o("voltage_scaling", "StaVoltageScaling", "EXACT", "INTERPOLATE",
          "Timing at voltages no library was characterized at"),
        # Incremental (§5.12)
        o("inc_full_threshold", "double", 0.3, 0.5,
          "Re-time everything when more than this fraction of the graph changed"),
        # Reports (§5.13)
        o("report_significant_digits", "int", 3, 4, "Digits after the decimal point in reports"),
        # Results (§5.8.10): the defaults of sta_update_timing
        o("result_retention", "int", 1, 3, "How many snapshots are kept, apart from those marked keep"),
        o("path_max_paths", "int", 10, 5, "Paths sta_update_timing keeps per path group"),
        o("path_nworst", "int", 1, 2, "Paths sta_update_timing keeps per endpoint"),
        o("path_delay_type", "StaPathDelayType", "MIN_MAX", "MAX", "Checks sta_update_timing reports"),
        o("max_violations", "int", 10000, 100, "Most violations sta_update_timing keeps per kind"),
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
        Field(name="reset_path", description="-reset_path (an extension): it replaced the paths' earlier exceptions", type="bool",
              example=True),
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
        Field(name="weight", description="-weight (default 1)", type="double", example=2.0),
        Field(name="critical_range", description="-critical_range (default 0)", type="time", example=1e-10),
    ])


def _mode():
    fields = [
        Field(name="name", description="Its name; sta_read_sdc without -mode uses 'default'", type="str", example="func",
              index=True, read_only=True),
        Field(name="power_state", description="The UPF power state it is analysed in (STA-131); empty for none",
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
        "create_sta_mode and current_sta_mode wait for Layout Engine (plan §5.5)",
        fields,
        # Generated creates don't apply defaults yet, so create_sta_mode would need every unit.
        tcl_create=False,
    )


def _scenario_classes():
    """Corners and scenarios (STA-040, plan §5.5). Libraries and RC corners are
    named: neither is saved. Generated creates don't apply `default`: numbers with
    one are optional (unset meaning the default), and switches on by default are
    optional StaSwitch fields, unset meaning ON (model/scenario.hpp). An omitted
    optional bool is false, not unset."""
    switch = enum("StaSwitch", "On or off", [("ON", "on"), ("OFF", "off")])
    corner = input_class("StaCorner", "A PVT and extraction corner: the libraries and RC corners a scenario times with", [
        Field(name="name", description="Its name", type="str", example="slow", index=True, read_only=True),
        Field(name="library_names", description="Its libraries in link order (empty: every loaded library, in load order)", type="str",
              example="sta_ss", is_list=True),
        Field(name="early_library_names", description="Libraries for early (min) analysis, if they differ (empty: library_names)",
              type="str", example="sta_ff", is_list=True),
        Field(name="late_library_names", description="Libraries for late (max) analysis, if they differ (empty: library_names)",
              type="str", example="sta_ss", is_list=True),
        Field(name="process", description="Process factor (unset: 1)", type="double", example=1.2, is_optional=True),
        Field(name="voltage", description="Nominal voltage (unset: the libraries' own)", type="voltage", example=0.81, is_optional=True),
        Field(name="temperature", description="Temperature, Celsius (unset: 25)", type="double", example=125.0, is_optional=True),
        Field(name="rc_corner_early", description="The RcCorner for early analysis, by name (unset: the only one, if any)", type="str",
              example="cbest", is_optional=True),
        Field(name="rc_corner_late", description="The RcCorner for late analysis, by name (unset: rc_corner_early)", type="str",
              example="cworst", is_optional=True),
        _children("supply_voltages", "StaSupplyVoltage", "Its supply-net voltage overrides"),
    ])
    supply = input_class("StaSupplyVoltage", "A corner's voltage for one supply net", [
        Field(name="corner", description="The corner", type="StaCorner", parent="supply_voltages"),
        Field(name="name", description="The supply net, by name", type="str", example="VDDL", index=True, unique_per_parent=True,
              read_only=True),
        Field(name="voltage", description="Its voltage", type="voltage", example=0.72),
    ])
    scenario = input_class("StaScenario", "A mode timed at a corner, with its analyses",
                           [
        Field(name="name", description="Its name", type="str", example="func_slow", index=True, read_only=True),
        Field(name="mode", description="The mode", type="StaMode"),
        Field(name="corner", description="The corner", type="StaCorner"),
        Field(name="setup", description="Setup (max) analysis", type="StaSwitch", example="OFF", is_optional=True),
        Field(name="hold", description="Hold (min) analysis", type="StaSwitch", example="OFF", is_optional=True),
        Field(name="drv", description="Design-rule (transition, capacitance, fanout) checks", type="StaSwitch", example="OFF", is_optional=True),
        Field(name="si", description="Crosstalk delay analysis", type="bool", example=True),
        Field(name="noise", description="Noise (glitch) analysis", type="bool", example=True),
        Field(name="active", description="Timed by sta_update_timing", type="StaSwitch", example="OFF", is_optional=True),
    ])
    return [switch, corner, supply, scenario]


# ---------------------------------------------------------------------------
# Liberty libraries (STA-011, plan §5.1.2): imported, so session-only and
# never in undo history; sta_read_liberty makes them, users read them and may
# delete a whole library. Values are SI. Classes for functions and
# sequentials, CCS, LVF, noise and multi-voltage data come with STA-012…016.
# ---------------------------------------------------------------------------

def _f(name, type, example, description, **extra):
    return Field(name=name, description=description, type=type, example=example, read_only=True, **extra)


def _children(name, type, description):
    return Field(name=name, description=description, type=type, is_list=True, is_child=True)


def _library_enums():
    timing_types = [
        ("COMBINATIONAL", "Combinational, both output edges"),
        ("COMBINATIONAL_RISE", "Combinational, rising output only"),
        ("COMBINATIONAL_FALL", "Combinational, falling output only"),
        ("THREE_STATE_ENABLE", "Output enabled from high impedance"),
        ("THREE_STATE_DISABLE", "Output disabled to high impedance"),
        ("THREE_STATE_ENABLE_RISE", "Output enabled, rising"),
        ("THREE_STATE_ENABLE_FALL", "Output enabled, falling"),
        ("THREE_STATE_DISABLE_RISE", "Output disabled from high"),
        ("THREE_STATE_DISABLE_FALL", "Output disabled from low"),
        ("RISING_EDGE", "Clock-to-output on the rising clock edge"),
        ("FALLING_EDGE", "Clock-to-output on the falling clock edge"),
        ("PRESET", "Asynchronous preset to output"),
        ("CLEAR", "Asynchronous clear to output"),
        ("SETUP_RISING", "Setup check against the rising clock edge"),
        ("SETUP_FALLING", "Setup check against the falling clock edge"),
        ("HOLD_RISING", "Hold check against the rising clock edge"),
        ("HOLD_FALLING", "Hold check against the falling clock edge"),
        ("RECOVERY_RISING", "Recovery check against the rising clock edge"),
        ("RECOVERY_FALLING", "Recovery check against the falling clock edge"),
        ("REMOVAL_RISING", "Removal check against the rising clock edge"),
        ("REMOVAL_FALLING", "Removal check against the falling clock edge"),
        ("SKEW_RISING", "Skew check, rising"),
        ("SKEW_FALLING", "Skew check, falling"),
        ("NON_SEQ_SETUP_RISING", "Non-sequential setup, rising"),
        ("NON_SEQ_SETUP_FALLING", "Non-sequential setup, falling"),
        ("NON_SEQ_HOLD_RISING", "Non-sequential hold, rising"),
        ("NON_SEQ_HOLD_FALLING", "Non-sequential hold, falling"),
        ("NOCHANGE_HIGH_HIGH", "No-change check, high pulse, high level"),
        ("NOCHANGE_HIGH_LOW", "No-change check, high pulse, low level"),
        ("NOCHANGE_LOW_HIGH", "No-change check, low pulse, high level"),
        ("NOCHANGE_LOW_LOW", "No-change check, low pulse, low level"),
        ("MIN_PULSE_WIDTH", "Minimum pulse width"),
        ("MINIMUM_PERIOD", "Minimum clock period"),
        ("MAX_CLOCK_TREE_PATH", "Longest clock path inside the cell"),
        ("MIN_CLOCK_TREE_PATH", "Shortest clock path inside the cell"),
        ("RETAINING_RISE", "Output retention, rising (stored, not used)"),
        ("RETAINING_FALL", "Output retention, falling (stored, not used)"),
    ]
    variables = [
        ("NONE", "No axis"),
        ("INPUT_NET_TRANSITION", "Input transition (time)"),
        ("TOTAL_OUTPUT_NET_CAPACITANCE", "Output load (capacitance)"),
        ("RELATED_PIN_TRANSITION", "Transition at the related pin (time)"),
        ("CONSTRAINED_PIN_TRANSITION", "Transition at the constrained pin (time)"),
        ("RELATED_OUT_TOTAL_OUTPUT_NET_CAPACITANCE", "Load on a multi-output cell's related output (capacitance)"),
        ("OUTPUT_NET_LENGTH", "Output net length (m)"),
        ("OUTPUT_NET_WIRE_CAP", "Output wire capacitance"),
        ("OUTPUT_NET_PIN_CAP", "Output pin capacitance"),
        ("INPUT_TRANSITION_TIME", "Input transition of a CCS table (time)"),
        ("TIME", "Time"),
        ("INPUT_NOISE_WIDTH", "Noise pulse width (time)"),
        ("INPUT_NOISE_HEIGHT", "Noise pulse height (voltage)"),
        ("INPUT_VOLTAGE", "Input voltage"),
        ("OUTPUT_VOLTAGE", "Output voltage"),
        ("NORMALIZED_VOLTAGE", "Voltage as a fraction of the supply"),
        ("PATH_DEPTH", "AOCV path depth (cells)"),
        ("PATH_DISTANCE", "AOCV path distance (m)"),
        ("IV_OUTPUT_VOLTAGE", "Output voltage of an I-V (steady-state current) table"),
    ]
    p = dict(persistent=False)
    return [
        enum("StaPinDirection", "A library pin's direction", [
            ("INPUT", "Input"),
            ("OUTPUT", "Output"),
            ("INOUT", "Bidirectional"),
            ("INTERNAL", "Internal node"),
        ], **p),
        enum("StaTimingType", "A timing arc's Liberty timing_type", timing_types, **p),
        enum("StaTimingSense", "A timing arc's unateness", [
            ("NONE", "Not given in the library"),
            ("POSITIVE_UNATE", "Output follows input"),
            ("NEGATIVE_UNATE", "Output inverts input"),
            ("NON_UNATE", "Either"),
        ], **p),
        enum("StaTableKind", "What a library table holds", [
            ("CELL_RISE", "Delay to a rising output"),
            ("CELL_FALL", "Delay to a falling output"),
            ("RISE_TRANSITION", "Rising output transition"),
            ("FALL_TRANSITION", "Falling output transition"),
            ("RISE_CONSTRAINT", "Check value, rising constrained pin"),
            ("FALL_CONSTRAINT", "Check value, falling constrained pin"),
            ("RISE_PROPAGATION", "Propagation delay to a rising output (with transition tables)"),
            ("FALL_PROPAGATION", "Propagation delay to a falling output (with transition tables)"),
            ("RETAINING_RISE", "Retention time, rising"),
            ("RETAINING_FALL", "Retention time, falling"),
            ("RETAIN_RISE_SLEW", "Transition during retention, rising"),
            ("RETAIN_FALL_SLEW", "Transition during retention, falling"),
            ("OUTPUT_CURRENT_RISE", "CCS output current vectors, rising output"),
            ("OUTPUT_CURRENT_FALL", "CCS output current vectors, falling output"),
            ("RECEIVER_CAPACITANCE1_RISE", "CCS receiver capacitance, first part of a rising input"),
            ("RECEIVER_CAPACITANCE1_FALL", "CCS receiver capacitance, first part of a falling input"),
            ("RECEIVER_CAPACITANCE2_RISE", "CCS receiver capacitance, second part of a rising input"),
            ("RECEIVER_CAPACITANCE2_FALL", "CCS receiver capacitance, second part of a falling input"),
            ("NORMALIZED_DRIVER_WAVEFORM", "Time at which a driver waveform reaches each fraction of the supply"),
            ("OCV_DERATE_FACTORS", "AOCV derate factors by path depth and distance"),
            ("DC_CURRENT", "CCSN: DC current of a stage by input and output voltage"),
            ("OUTPUT_VOLTAGE_RISE", "CCSN: rising output voltage vectors"),
            ("OUTPUT_VOLTAGE_FALL", "CCSN: falling output voltage vectors"),
            ("PROPAGATED_NOISE_HIGH", "CCSN: output voltage vectors for propagated noise on a high output"),
            ("PROPAGATED_NOISE_LOW", "CCSN: output voltage vectors for propagated noise on a low output"),
            ("NOISE_IMMUNITY_HIGH", "Largest noise height tolerated on a high input"),
            ("NOISE_IMMUNITY_LOW", "Largest noise height tolerated on a low input"),
            ("NOISE_IMMUNITY_ABOVE_HIGH", "Largest noise height tolerated above the high rail"),
            ("NOISE_IMMUNITY_BELOW_LOW", "Largest noise height tolerated below the low rail"),
            ("PROPAGATED_NOISE_HEIGHT_HIGH", "Height of noise propagated to a high output"),
            ("PROPAGATED_NOISE_HEIGHT_LOW", "Height of noise propagated to a low output"),
            ("PROPAGATED_NOISE_HEIGHT_ABOVE_HIGH", "Height of noise propagated above the high rail"),
            ("PROPAGATED_NOISE_HEIGHT_BELOW_LOW", "Height of noise propagated below the low rail"),
            ("PROPAGATED_NOISE_WIDTH_HIGH", "Width of noise propagated to a high output"),
            ("PROPAGATED_NOISE_WIDTH_LOW", "Width of noise propagated to a low output"),
            ("PROPAGATED_NOISE_WIDTH_ABOVE_HIGH", "Width of noise propagated above the high rail"),
            ("PROPAGATED_NOISE_WIDTH_BELOW_LOW", "Width of noise propagated below the low rail"),
            ("STEADY_STATE_CURRENT_HIGH", "Output current of a high output by output voltage (I-V)"),
            ("STEADY_STATE_CURRENT_LOW", "Output current of a low output by output voltage (I-V)"),
            ("STEADY_STATE_CURRENT_TRISTATE", "Output current of a three-state output by output voltage (I-V)"),
        ], **p),
        enum("StaTableVariable", "A table axis's Liberty variable", variables, **p),
        enum("StaPinGroupKind", "A group of a cell's pins", [
            ("BUS", "A bus: its bits are pins named NAME[i]"),
            ("BUNDLE", "A bundle: its members are pins of their own names"),
        ], **p),
        enum("StaSequentialKind", "The Liberty group a sequential element comes from", [
            ("FF", "ff: an edge-triggered flip-flop"),
            ("LATCH", "latch: a level-sensitive latch"),
            ("FF_BANK", "One bit of an ff_bank"),
            ("LATCH_BANK", "One bit of a latch_bank"),
            ("STATETABLE", "statetable"),
        ], **p),
        enum("StaRegisterClass", "What kind of storage a cell holds", [
            ("NONE", "Combinational"),
            ("FLIP_FLOP", "Edge-triggered flip-flop"),
            ("MASTER_SLAVE", "Master-slave flip-flop (clocked_on_also)"),
            ("LATCH", "Level-sensitive latch"),
            ("FLIP_FLOP_BANK", "Multibit flip-flop (ff_bank)"),
            ("LATCH_BANK", "Multibit latch (latch_bank)"),
            ("STATETABLE", "Described only by a statetable"),
        ], **p),
        enum("StaClockGateRole", "A pin's role in an integrated clock-gating cell", [
            ("NONE", "None"),
            ("CLOCK", "clock_gate_clock_pin"),
            ("ENABLE", "clock_gate_enable_pin"),
            ("TEST", "clock_gate_test_pin"),
            ("OBSERVE", "clock_gate_obs_pin"),
            ("OUTPUT", "clock_gate_out_pin"),
        ], **p),
        enum("StaTableStatistic", "What a timing table's values are: nominal, or an LVF statistic of it", [
            ("NOMINAL", "The nominal value (cell_rise, ...)"),
            ("SIGMA", "LVF one-sigma offset (ocv_sigma_*)"),
            ("MEAN_SHIFT", "Moment LVF mean shift (ocv_mean_shift_*)"),
            ("STD_DEV", "Moment LVF standard deviation (ocv_std_dev_*)"),
            ("SKEWNESS", "Moment LVF skewness, the cube root of the third central moment, in time (ocv_skewness_*)"),
        ], **p),
        enum("StaSigmaType", "Which arrivals an LVF table applies to", [
            ("EARLY_AND_LATE", "Both (the default)"),
            ("EARLY", "Early"),
            ("LATE", "Late"),
        ], **p),
        enum("StaPgType", "A pg_pin's pg_type", [
            ("NONE", "Not given"),
            ("PRIMARY_POWER", "primary_power"),
            ("PRIMARY_GROUND", "primary_ground"),
            ("BACKUP_POWER", "backup_power"),
            ("BACKUP_GROUND", "backup_ground"),
            ("INTERNAL_POWER", "internal_power"),
            ("INTERNAL_GROUND", "internal_ground"),
            ("PWELL", "pwell (a regular well)"),
            ("NWELL", "nwell (a regular well)"),
            ("DEEPPWELL", "deeppwell (an isolation well)"),
            ("DEEPNWELL", "deepnwell (an isolation well)"),
        ], **p),
        enum("StaLevelShifterType", "A level shifter's level_shifter_type", [
            ("NONE", "Not given"),
            ("LH", "Low to high"),
            ("HL", "High to low"),
            ("HL_LH", "Either way"),
        ], **p),
        enum("StaSwitchCellType", "A switch cell's switch_cell_type", [
            ("NONE", "Not a switch cell"),
            ("COARSE_GRAIN", "coarse_grain"),
            ("FINE_GRAIN", "fine_grain"),
        ], **p),
        enum("StaRetentionPinClass", "A retention_pin's pin class", [
            ("NONE", "Not a retention pin"),
            ("SAVE", "save"),
            ("RESTORE", "restore"),
            ("SAVE_RESTORE", "save_restore"),
        ], **p),
        enum("StaCcsnStageKind", "Which CCS noise group a stage is", [
            ("FIRST_STAGE", "ccsn_first_stage"),
            ("LAST_STAGE", "ccsn_last_stage"),
            ("INPUT_CCB", "input_ccb (named, referenced)"),
            ("OUTPUT_CCB", "output_ccb (named, referenced)"),
        ], **p),
        enum("StaCcsnStageType", "A CCS noise stage's stage_type", [
            ("NONE", "Not given"),
            ("PULL_UP", "Output always pulled up"),
            ("PULL_DOWN", "Output always pulled down"),
            ("BOTH", "Pulled up or down"),
        ], **p),
        enum("StaOcvRfType", "Which transitions an ocv_derate_factors table derates", [
            ("RISE_AND_FALL", "Both"),
            ("RISE", "Rising"),
            ("FALL", "Falling"),
        ], **p),
        enum("StaOcvDerateType", "Which arrivals an ocv_derate_factors table derates", [
            ("EARLY", "Early"),
            ("LATE", "Late"),
        ], **p),
        enum("StaOcvPathType", "Which paths an ocv_derate_factors table derates", [
            ("CLOCK_AND_DATA", "Both"),
            ("CLOCK", "Clock paths"),
            ("DATA", "Data paths"),
        ], **p),
    ]


def _library_classes():
    library = imported_class(
        "StaLibrary",
        "A Liberty library read by sta_read_liberty; deleting it deletes its cells",
        [
            Field(name="name", description="The library's name", type="str", example="slow", index=True, read_only=True),
            _f("file", "str", "slow.lib", "The file it was read from"),
            _f("delay_model", "str", "table_lookup", "Liberty delay_model"),
            _f("time_unit", "time", 1e-12, "The library's time unit"),
            _f("capacitance_unit", "capacitance", 1e-15, "The library's capacitance unit"),
            _f("voltage_unit", "voltage", 0.001, "The library's voltage unit"),
            _f("current_unit", "current", 1e-06, "The library's current unit"),
            _f("resistance_unit", "resistance", 1.0, "The library's pulling resistance unit"),
            _f("power_unit", "power", 1e-06, "The library's leakage power unit"),
            _f("distance_unit", "double", 1e-3, "The library's distance unit, in metres"),
            _f("nom_process", "double", 1.5, "Nominal process"),
            _f("nom_voltage", "voltage", 0.9, "Nominal voltage"),
            _f("nom_temperature", "double", 125.0, "Nominal temperature (degrees C)"),
            _f("input_threshold_pct_rise", "double", 40.0, "Rising input delay threshold (%)"),
            _f("input_threshold_pct_fall", "double", 40.0, "Falling input delay threshold (%)"),
            _f("output_threshold_pct_rise", "double", 40.0, "Rising output delay threshold (%)"),
            _f("output_threshold_pct_fall", "double", 40.0, "Falling output delay threshold (%)"),
            _f("slew_lower_threshold_pct_rise", "double", 10.0, "Lower rising slew threshold (%)"),
            _f("slew_lower_threshold_pct_fall", "double", 10.0, "Lower falling slew threshold (%)"),
            _f("slew_upper_threshold_pct_rise", "double", 90.0, "Upper rising slew threshold (%)"),
            _f("slew_upper_threshold_pct_fall", "double", 90.0, "Upper falling slew threshold (%)"),
            _f("slew_derate_from_library", "double", 0.5, "Scales library transitions to the slew thresholds"),
            _f("default_max_transition", "time", 1e-9, "Default max_transition", is_optional=True),
            _f("default_max_capacitance", "capacitance", 1e-13, "Default max_capacitance", is_optional=True),
            _f("default_max_fanout", "double", 8.0, "Default max_fanout", is_optional=True),
            _f("default_fanout_load", "double", 2.0, "Default fanout_load", is_optional=True),
            _f("default_input_pin_cap", "capacitance", 1e-15, "Default input pin capacitance", is_optional=True),
            _f("default_output_pin_cap", "capacitance", 1e-15, "Default output pin capacitance", is_optional=True),
            _f("default_inout_pin_cap", "capacitance", 1e-15, "Default inout pin capacitance", is_optional=True),
            _f("default_wire_load", "str", "5K", "Default wire load"),
            _f("default_wire_load_mode", "str", "top", "Default wire load mode"),
            _f("default_wire_load_selection", "str", "sel", "Default wire load selection"),
            _f("default_operating_conditions", "str", "typical", "Default operating conditions"),
            _f("default_ocv_derate_group", "str", "aocv", "default_ocv_derate_group: the ocv_derate group of cells that name none"),
            _f("default_ocv_derate_distance_group", "str", "dist", "default_ocv_derate_distance_group: the distance derate of LVF sigma for cells that name none"),
            _f("ocv_arc_depth", "double", 2.0, "ocv_arc_depth: each arc's AOCV depth unless its cell or timing group gives one", default=1.0),
            _f("k_factor_names", "str", "k_volt_cell_rise", "k-factor attributes, in file order", is_list=True),
            _f("k_factor_values", "double", 0.1, "Their values, in the same order", is_list=True),
            _f("unsupported_attributes", "str", "pin/internal_power", "Groups and attributes STA doesn't model, as parent/name", is_list=True),
            _f("unsupported_counts", "int", 2, "How often each was seen, in the same order", is_list=True),
            _f("skipped", "str", "ccs", "Kinds of data left out when it was read (ccs, noise, lvf)", is_list=True),
            _children("cells", "StaLibCell", "The library's cells"),
            _children("driver_waveforms", "StaLibTable", "Its normalized_driver_waveform tables"),
            _children("ocv_derates", "StaLibOcvDerate", "Its ocv_derate groups"),
            _children("voltages", "StaLibVoltage", "Its voltage_map entries"),
            _children("operating_conditions", "StaLibOperatingConditions", "Its operating_conditions groups"),
            _children("wire_loads", "StaWireLoad", "Its wire_load groups"),
            _children("wire_load_selections", "StaWireLoadSelection", "Its wire_load_selection groups"),
        ],
        tcl_delete=True,
        tcl_plural="sta_libraries",
    )
    operating_conditions = imported_class(
        "StaLibOperatingConditions",
        "A library's operating_conditions group",
        [
            Field(name="library", description="Its library", type="StaLibrary", parent="operating_conditions"),
            Field(name="name", description="Its name", type="str", example="worst", index=True, unique_per_parent=True, read_only=True),
            _f("process", "double", 1.2, "Process"),
            _f("voltage", "voltage", 0.81, "Voltage"),
            _f("temperature", "double", 125.0, "Temperature (degrees C)"),
            _f("tree_type", "str", "balanced_tree", "Wire tree type"),
        ],
        tcl_plural="sta_lib_operating_conditions",
    )
    wire_load = imported_class(
        "StaWireLoad",
        "A library's wire_load group",
        [
            Field(name="library", description="Its library", type="StaLibrary", parent="wire_loads"),
            Field(name="name", description="Its name", type="str", example="5K", index=True, unique_per_parent=True, read_only=True),
            _f("resistance", "double", 1e3, "Resistance per unit length, in the library's units"),
            _f("capacitance", "double", 1e-15, "Capacitance per unit length, in the library's units"),
            _f("area", "double", 0.5, "Area per unit length"),
            _f("slope", "double", 2.0, "Length per fanout beyond the table"),
            _f("fanouts", "int", 3, "fanout_length fanouts", is_list=True),
            _f("lengths", "double", 4.5, "fanout_length lengths (library distance units)", is_list=True),
        ],
    )
    wire_load_selection = imported_class(
        "StaWireLoadSelection",
        "A library's wire_load_selection group: wire loads by design area",
        [
            Field(name="library", description="Its library", type="StaLibrary", parent="wire_load_selections"),
            Field(name="name", description="Its name", type="str", example="sel", index=True, unique_per_parent=True, read_only=True),
            _f("min_areas", "double", 10.0, "Each row's smallest area", is_list=True),
            _f("max_areas", "double", 100.0, "Each row's largest area", is_list=True),
            _f("wire_loads", "str", "5K", "Each row's wire load", is_list=True),
        ],
    )
    cell = imported_class(
        "StaLibCell",
        "A library cell",
        [
            Field(name="library", description="Its library", type="StaLibrary", parent="cells"),
            Field(name="name", description="Its name", type="str", example="INV_X1", index=True, unique_per_parent=True, read_only=True),
            _f("area", "double", 1.5, "Area"),
            _f("dont_use", "bool", True, "dont_use"),
            _f("dont_touch", "bool", True, "dont_touch"),
            _f("is_macro", "bool", True, "is_macro_cell"),
            _f("is_pad", "bool", True, "pad_cell"),
            _f("footprint", "str", "inv", "cell_footprint"),
            _f("register_class", "StaRegisterClass", "FLIP_FLOP", "Its storage, from its ff, latch, bank and statetable groups"),
            _f("clock_gating", "str", "latch_posedge", "clock_gating_integrated_cell (empty when not a clock gate)"),
            _f("ocv_derate_group", "str", "aocv", "ocv_derate_group"),
            _f("ocv_derate_distance_group", "str", "dist", "ocv_derate_distance_group"),
            _f("ocv_arc_depth", "double", 2.0, "ocv_arc_depth, if given", is_optional=True),
            _children("pins", "StaLibPin", "Its pins; a bus's bits are pins named NAME[i]"),
            _children("pin_groups", "StaLibPinGroup", "Its buses and bundles"),
            _children("pg_pins", "StaLibPgPin", "Its power and ground pins"),
            _children("arcs", "StaLibArc", "Its timing arcs"),
            _children("sequentials", "StaLibSequential", "Its ff, latch and statetable groups; one per bit of a bank"),
            _children("modes", "StaLibMode", "Its mode_definition groups"),
            _f("is_level_shifter", "bool", True, "is_level_shifter"),
            _f("level_shifter_type", "StaLevelShifterType", "HL_LH", "level_shifter_type"),
            _f("input_voltage_range", "voltage", 0.8, "input_voltage_range: lower and upper bound; empty when not given", is_list=True),
            _f("output_voltage_range", "voltage", 1.0, "output_voltage_range: lower and upper bound; empty when not given", is_list=True),
            _f("is_isolation_cell", "bool", True, "is_isolation_cell"),
            _f("is_clock_isolation_cell", "bool", True, "is_clock_isolation_cell"),
            _f("always_on", "bool", True, "always_on"),
            _f("switch_cell_type", "StaSwitchCellType", "COARSE_GRAIN", "switch_cell_type"),
            _f("retention_cell", "str", "ret", "retention_cell (its style; empty when not a retention cell)"),
            _children("ocv_derates", "StaLibOcvDerate", "Its own ocv_derate groups, for this cell only"),
        ],
    )
    pin = imported_class(
        "StaLibPin",
        "A library cell's pin, or one bit of a bus",
        [
            Field(name="cell", description="Its cell", type="StaLibCell", parent="pins"),
            Field(name="name", description="Its name (NAME[i] for a bus bit)", type="str", example="A", index=True, unique_per_parent=True, read_only=True),
            _f("direction", "StaPinDirection", "OUTPUT", "Direction"),
            _f("bus", "str", "D", "The bus or bundle it belongs to, if any"),
            _f("bit", "int", 3, "Its bit in the bus (-1 when not a bus bit)", default=-1),
            _f("capacitance", "capacitance", 2e-15, "capacitance"),
            _f("rise_capacitance", "capacitance", 2e-15, "rise_capacitance (capacitance when not given)"),
            _f("fall_capacitance", "capacitance", 2e-15, "fall_capacitance (capacitance when not given)"),
            _f("rise_capacitance_min", "capacitance", 1e-15, "rise_capacitance_range low end", is_optional=True),
            _f("rise_capacitance_max", "capacitance", 3e-15, "rise_capacitance_range high end", is_optional=True),
            _f("fall_capacitance_min", "capacitance", 1e-15, "fall_capacitance_range low end", is_optional=True),
            _f("fall_capacitance_max", "capacitance", 3e-15, "fall_capacitance_range high end", is_optional=True),
            _f("max_capacitance", "capacitance", 1e-13, "max_capacitance", is_optional=True),
            _f("min_capacitance", "capacitance", 1e-16, "min_capacitance", is_optional=True),
            _f("max_transition", "time", 1e-9, "max_transition", is_optional=True),
            _f("min_transition", "time", 1e-12, "min_transition", is_optional=True),
            _f("max_fanout", "double", 8.0, "max_fanout", is_optional=True),
            _f("min_fanout", "double", 1.0, "min_fanout", is_optional=True),
            _f("fanout_load", "double", 2.0, "fanout_load", is_optional=True),
            _f("function", "str", "!A", "function"),
            _f("three_state", "str", "!EN", "three_state"),
            _f("state_function", "str", "CK & IQ", "state_function"),
            _f("internal_node", "str", "IQ", "internal_node"),
            _f("power_down_function", "str", "!VDD | VSS", "power_down_function"),
            _f("register_clock", "bool", True, "Clocks a register: in clocked_on, clocked_on_also, enable or enable_also"),
            _f("register_data", "bool", True, "Feeds a register: in next_state or data_in"),
            _f("register_clear", "bool", True, "In a register's clear"),
            _f("register_preset", "bool", True, "In a register's preset"),
            _f("state_variable", "str", "IQ", "The register variable or internal node its function reads, if it is just that"),
            _f("state_inverted", "bool", True, "Whether its function inverts state_variable"),
            _f("clock_gate_role", "StaClockGateRole", "ENABLE", "Its clock_gate_*_pin role"),
            _f("driver_waveform", "str", "ramp", "driver_waveform: its normalized_driver_waveform, both edges"),
            _f("driver_waveform_rise", "str", "ramp", "driver_waveform_rise"),
            _f("driver_waveform_fall", "str", "ramp", "driver_waveform_fall"),
            _f("is_clock", "bool", True, "clock : true"),
            _f("related_power_pin", "str", "VDD", "related_power_pin"),
            _f("related_ground_pin", "str", "VSS", "related_ground_pin"),
            _f("min_pulse_width_high", "time", 1e-10, "min_pulse_width_high", is_optional=True),
            _f("min_pulse_width_low", "time", 1e-10, "min_pulse_width_low", is_optional=True),
            _f("min_period", "time", 1e-9, "min_period", is_optional=True),
            _f("power_pin", "StaLibPgPin", None, "Its power rail: related_power_pin, else the cell's only primary_power pg_pin", is_optional=True),
            _f("ground_pin", "StaLibPgPin", None, "Its ground rail: related_ground_pin, else the cell's only primary_ground pg_pin", is_optional=True),
            _f("related_bias_pins", "str", "VNW", "related_bias_pin: its well pg_pins", is_list=True),
            _f("input_signal_level", "str", "VDDL", "input_signal_level: a voltage_map name"),
            _f("output_signal_level", "str", "VDDH", "output_signal_level: a voltage_map name"),
            _f("input_signal_level_high", "voltage", 0.8, "input_signal_level_high", is_optional=True),
            _f("input_signal_level_low", "voltage", 0.1, "input_signal_level_low", is_optional=True),
            _f("output_signal_level_high", "voltage", 0.8, "output_signal_level_high", is_optional=True),
            _f("output_signal_level_low", "voltage", 0.1, "output_signal_level_low", is_optional=True),
            _f("level_shifter_data_pin", "bool", True, "level_shifter_data_pin"),
            _f("level_shifter_enable_pin", "bool", True, "level_shifter_enable_pin"),
            _f("isolation_cell_data_pin", "bool", True, "isolation_cell_data_pin"),
            _f("isolation_cell_enable_pin", "bool", True, "isolation_cell_enable_pin"),
            _f("clock_isolation_cell_clock_pin", "bool", True, "clock_isolation_cell_clock_pin"),
            _f("isolation_enable_condition", "str", "EN", "isolation_enable_condition (an internally isolated pin's)"),
            _f("switch_pin", "bool", True, "switch_pin"),
            _f("switch_function", "str", "CTL", "switch_function"),
            _f("pg_function", "str", "VDD1 & EN", "pg_function"),
            _f("always_on", "bool", True, "always_on"),
            _f("retention_pin_class", "StaRetentionPinClass", "SAVE", "retention_pin: its pin class"),
            _f("retention_disable_value", "int", 1, "retention_pin: its value in normal mode", is_optional=True),
            _f("hyperbolic_noise_high", "double", 0.3, "hyperbolic_noise_high: height (V), area (V*s) and width (s) coefficients; empty when not given", is_list=True),
            _f("hyperbolic_noise_low", "double", 0.3, "hyperbolic_noise_low, as hyperbolic_noise_high", is_list=True),
            _f("hyperbolic_noise_above_high", "double", 0.3, "hyperbolic_noise_above_high, as hyperbolic_noise_high", is_list=True),
            _f("hyperbolic_noise_below_low", "double", 0.3, "hyperbolic_noise_below_low, as hyperbolic_noise_high", is_list=True),
            _children("tables", "StaLibTable", "Its receiver_capacitance tables"),
            _children("ccsn_stages", "StaLibCcsnStage", "Its ccsn_first_stage, ccsn_last_stage, input_ccb and output_ccb groups"),
        ],
    )
    pin_group = imported_class(
        "StaLibPinGroup",
        "A cell's bus or bundle; its bits or members are pins of the cell",
        [
            Field(name="cell", description="Its cell", type="StaLibCell", parent="pin_groups"),
            Field(name="name", description="Its name", type="str", example="D", index=True, unique_per_parent=True, read_only=True),
            _f("kind", "StaPinGroupKind", "BUNDLE", "Bus or bundle"),
            _f("bus_type", "str", "bus4", "A bus's bus_type"),
            _f("bit_from", "int", 3, "A bus's first bit"),
            _f("bit_to", "int", 3, "A bus's last bit"),
            _f("direction", "StaPinDirection", "OUTPUT", "Direction"),
            _f("members", "str", "D[0]", "Its pins' names, in order", is_list=True),
        ],
    )
    pg_pin = imported_class(
        "StaLibPgPin",
        "A cell's power or ground pin",
        [
            Field(name="cell", description="Its cell", type="StaLibCell", parent="pg_pins"),
            Field(name="name", description="Its name", type="str", example="VDD", index=True, unique_per_parent=True, read_only=True),
            _f("pg_type", "StaPgType", "PRIMARY_POWER", "pg_type"),
            _f("user_pg_type", "str", "my_rail", "user_pg_type"),
            _f("voltage_name", "str", "VDD", "voltage_name: a voltage_map name"),
            _f("voltage", "voltage", 0.9, "voltage_name's voltage in the library's voltage_map", is_optional=True),
            _f("direction", "StaPinDirection", "OUTPUT", "direction (INPUT when not given)"),
            _f("std_cell_main_rail", "bool", True, "std_cell_main_rail"),
            _f("related_bias_pins", "str", "VNW", "related_bias_pin: its well pg_pins", is_list=True),
            _f("physical_connection", "str", "device_layer", "physical_connection"),
            _f("permit_power_down", "bool", True, "permit_power_down"),
            _f("switch_function", "str", "CTL", "switch_function (a switch cell's controlled pg_pin)"),
            _f("pg_function", "str", "VDD1 & EN", "pg_function (a virtual or derived pg_pin)"),
        ],
    )
    arc = imported_class(
        "StaLibArc",
        "A timing arc: one related pin to one pin of a timing group",
        [
            Field(name="cell", description="Its cell", type="StaLibCell", parent="arcs"),
            _f("from_pin", "StaLibPin", None, "The related pin", is_optional=True),
            _f("to_pin", "StaLibPin", None, "The pin the timing group is in"),
            _f("related_output_pin", "StaLibPin", None, "related_output_pin, for multi-output cells", is_optional=True),
            _f("timing_type", "StaTimingType", "RISING_EDGE", "timing_type"),
            _f("timing_sense", "StaTimingSense", "NEGATIVE_UNATE", "timing_sense, or inferred from the pin's function"),
            _f("timing_sense_inferred", "bool", True, "Whether timing_sense was inferred, not given"),
            _f("when", "str", "!B", "when"),
            _f("sdf_cond", "str", "B == 1'b0", "sdf_cond"),
            _f("mode_name", "str", "test", "mode: its mode group"),
            _f("mode_value", "str", "scan", "mode: its value"),
            _f("ocv_arc_depth", "double", 0.5, "ocv_arc_depth, if given", is_optional=True),
            _f("steady_state_resistance_high", "resistance", 1e3, "steady_state_resistance_high", is_optional=True),
            _f("steady_state_resistance_low", "resistance", 1e3, "steady_state_resistance_low", is_optional=True),
            _f("steady_state_resistance_above_high", "resistance", 1e3, "steady_state_resistance_above_high", is_optional=True),
            _f("steady_state_resistance_below_low", "resistance", 1e3, "steady_state_resistance_below_low", is_optional=True),
            _f("tied_off", "bool", True, "tied_off: noise data only, of a tied-off output"),
            _f("active_input_ccbs", "str", "CCB_A", "active_input_ccb", is_list=True),
            _f("active_output_ccbs", "str", "CCB_Z", "active_output_ccb", is_list=True),
            _f("propagating_ccbs", "str", "CCB_A", "propagating_ccb: the related pin's input_ccb, then the output_ccb", is_list=True),
            _children("tables", "StaLibTable", "Its tables"),
            _children("ccsn_stages", "StaLibCcsnStage", "Its ccsn_first_stage and ccsn_last_stage groups"),
        ],
    )
    table = imported_class(
        "StaLibTable",
        "A lookup table of an arc, a pin or a library; values are SI, row-major over index_1, index_2, index_3",
        [
            Field(name="arc", description="Its arc, if an arc's", type="StaLibArc", parent="tables"),
            Field(name="pin", description="Its pin, if a pin's receiver_capacitance", type="StaLibPin", parent="tables"),
            Field(name="library", description="Its library, if a normalized_driver_waveform", type="StaLibrary", parent="driver_waveforms"),
            Field(name="ocv_derate", description="Its ocv_derate group, if an ocv_derate_factors table", type="StaLibOcvDerate", parent="tables"),
            Field(name="ccsn_stage", description="Its CCS noise stage, if a stage's table", type="StaLibCcsnStage", parent="tables"),
            _f("kind", "StaTableKind", "CELL_FALL", "What it holds"),
            _f("statistic", "StaTableStatistic", "SIGMA", "Nominal, or which LVF statistic of kind"),
            _f("sigma_type", "StaSigmaType", "LATE", "An LVF table's sigma_type"),
            _f("rf_type", "StaOcvRfType", "RISE", "An ocv_derate_factors table's rf_type"),
            _f("derate_type", "StaOcvDerateType", "LATE", "An ocv_derate_factors table's derate_type"),
            _f("path_type", "StaOcvPathType", "DATA", "An ocv_derate_factors table's path_type"),
            _f("template_name", "str", "delay_5x5", "Its lu_table_template (empty for a scalar)"),
            _f("variable_1", "StaTableVariable", "INPUT_NET_TRANSITION", "index_1's variable"),
            _f("variable_2", "StaTableVariable", "TOTAL_OUTPUT_NET_CAPACITANCE", "index_2's variable"),
            _f("variable_3", "StaTableVariable", "TIME", "index_3's variable"),
            _f("index_1", "double", 1e-11, "index_1 (SI)", is_list=True, shared_array=True),
            _f("index_2", "double", 1e-15, "index_2 (SI)", is_list=True, shared_array=True),
            _f("index_3", "double", 1e-9, "index_3 (SI)", is_list=True, shared_array=True),
            _f("values", "double", 1e-11, "values (SI)", is_list=True, shared_array=True),
            _f("name", "str", "ramp", "A normalized_driver_waveform's driver_waveform_name (empty for the default)"),
            _f("when", "str", "!B", "A pin's receiver_capacitance group's when"),
            _f("reference_times", "time", 1e-9, "CCS: each vector's reference_time, row-major over index_1, index_2",
               is_list=True, shared_array=True),
            _f("vector_offsets", "unsigned int", 3, "CCS: where each vector starts in times and currents, then their size",
               is_list=True, shared_array=True),
            _f("times", "time", 1e-9, "CCS: every vector's times, one after another", is_list=True, shared_array=True),
            _f("currents", "current", 1e-3, "CCS: every vector's currents, one after another", is_list=True, shared_array=True),
            _f("voltages", "voltage", 0.5, "CCSN: every vector's voltages, one after another", is_list=True, shared_array=True),
        ],
    )
    sequential = imported_class(
        "StaLibSequential",
        "A cell's ff, latch or statetable group; a bank gives one per bit",
        [
            Field(name="cell", description="Its cell", type="StaLibCell", parent="sequentials"),
            Field(name="name", description="Its name: variable_1, or the first internal node", type="str", example="IQ", index=True, unique_per_parent=True, read_only=True),
            _f("kind", "StaSequentialKind", "LATCH", "Which group"),
            _f("variable_1", "str", "IQ", "The state variable"),
            _f("variable_2", "str", "IQN", "The inverted state variable"),
            _f("bank", "str", "IQ", "A bank bit's bank (its variable_1 as written)"),
            _f("bit", "int", 3, "A bank bit's bit (-1 when not a bank)", default=-1),
            _f("bits", "int", 4, "A bank's width (1 when not a bank)", default=1),
            _f("clocked_on", "str", "CK", "clocked_on"),
            _f("clocked_on_also", "str", "!CK", "clocked_on_also"),
            _f("next_state", "str", "D", "next_state"),
            _f("enable", "str", "G", "enable"),
            _f("enable_also", "str", "G2", "enable_also"),
            _f("data_in", "str", "D", "data_in"),
            _f("clear", "str", "!RN", "clear"),
            _f("preset", "str", "!SN", "preset"),
            _f("clear_preset_var1", "str", "L", "clear_preset_var1"),
            _f("clear_preset_var2", "str", "H", "clear_preset_var2"),
            _f("input_nodes", "str", "D", "A statetable's input nodes", is_list=True),
            _f("internal_nodes", "str", "IQ", "A statetable's internal nodes", is_list=True),
            _f("table", "str", "H R : - : H", "A statetable's rows, one string each", is_list=True),
        ],
    )
    mode = imported_class(
        "StaLibMode",
        "A cell's mode_definition group; arcs name it in mode_name",
        [
            Field(name="cell", description="Its cell", type="StaLibCell", parent="modes"),
            Field(name="name", description="Its name", type="str", example="test", index=True, unique_per_parent=True, read_only=True),
            _f("values", "str", "scan", "Its mode_value names", is_list=True),
            _f("whens", "str", "SE", "Each value's when, in the same order", is_list=True),
            _f("sdf_conds", "str", "SE == 1'b1", "Each value's sdf_cond, in the same order", is_list=True),
        ],
    )
    ocv_derate = imported_class(
        "StaLibOcvDerate",
        "An ocv_derate group: AOCV derate factor tables, of the library or of one cell",
        [
            Field(name="library", description="Its library, if a library-level group", type="StaLibrary", parent="ocv_derates"),
            Field(name="cell", description="Its cell, if a cell-level group", type="StaLibCell", parent="ocv_derates"),
            _f("name", "str", "aocv", "Its name"),
            _children("tables", "StaLibTable", "Its ocv_derate_factors tables"),
        ],
    )
    ccsn_stage = imported_class(
        "StaLibCcsnStage",
        "A CCS noise stage (ccsn_first_stage, ccsn_last_stage, input_ccb, output_ccb) of a pin or an arc",
        [
            Field(name="pin", description="Its pin, if a pin's", type="StaLibPin", parent="ccsn_stages"),
            Field(name="arc", description="Its arc, if a timing group's", type="StaLibArc", parent="ccsn_stages"),
            _f("kind", "StaCcsnStageKind", "LAST_STAGE", "Which group"),
            _f("name", "str", "CCB_A", "An input_ccb's or output_ccb's name"),
            _f("is_needed", "bool", True, "is_needed (true when not given)"),
            _f("is_inverting", "bool", True, "is_inverting"),
            _f("is_pass_gate", "bool", True, "is_pass_gate"),
            _f("stage_type", "StaCcsnStageType", "PULL_UP", "stage_type"),
            _f("miller_cap_rise", "capacitance", 1e-15, "miller_cap_rise", is_optional=True),
            _f("miller_cap_fall", "capacitance", 1e-15, "miller_cap_fall", is_optional=True),
            _f("related_ccb_node", "str", "net1", "related_ccb_node"),
            _f("when", "str", "!B", "when"),
            _f("mode_name", "str", "test", "mode: its mode group"),
            _f("mode_value", "str", "scan", "mode: its value"),
            _f("signal_level", "str", "VDD", "input_signal_level or output_signal_level"),
            _children("tables", "StaLibTable", "Its dc_current, output_voltage and propagated_noise tables"),
        ],
    )
    voltage = imported_class(
        "StaLibVoltage",
        "A library's voltage_map entry: a supply name and its voltage",
        [
            Field(name="library", description="Its library", type="StaLibrary", parent="voltages"),
            Field(name="name", description="The supply's name", type="str", example="VDDL", index=True, unique_per_parent=True, read_only=True),
            _f("voltage", "voltage", 0.7, "Its voltage"),
        ],
    )
    return [library, voltage, operating_conditions, wire_load, wire_load_selection, cell, pin, pin_group, pg_pin, arc, table,
            sequential, mode, ocv_derate, ccsn_stage]


def extend(schema):
    _clock_classes()
    _io_classes()
    _exception_classes()
    _condition_classes()
    classes = (_analysis_enums() + [_analysis()] + _constraint_enums() + [_mode()] + [klass for klass, _ in CONSTRAINTS] + EXTRA_INPUTS
               + _scenario_classes()
               + _library_enums()
               + _library_classes())
    errors = check_kinds(classes)
    if errors:
        raise ValueError("sta schema: " + "; ".join(errors))
    schema.classes.extend(classes)
