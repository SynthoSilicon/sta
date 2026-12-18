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
    if kind == RESULT:
        # Results are only made by sta_update_timing and friends.
        options.setdefault("tcl_create", False)
        options.setdefault("tcl_update", False)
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
            description="The design being timed (set by sta_link)",
            type="Design",
            is_optional=True,
        ),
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


def extend(schema):
    classes = _analysis_enums() + [_analysis()]
    errors = check_kinds(classes)
    if errors:
        raise ValueError("sta schema: " + "; ".join(errors))
    schema.classes.extend(classes)
