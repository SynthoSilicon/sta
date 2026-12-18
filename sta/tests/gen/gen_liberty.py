#!/usr/bin/env python3
"""Writes STA's synthetic Liberty libraries (plan §7.1) and their Verilog
cell stubs. Deterministic and dependency-free: run it again and the files are
byte-identical. The output is committed, so tests never run Python.

Every table is a closed form, so a test can compute expected values exactly:
  delay, transition   v = a + b * S_in + c * C_load      (index_1 S_in, index_2 C_load)
  setup, hold, ...    v = a + b * S_related + c * S_constrained
with S in ns and C in pF. The coefficients of every arc are written beside
each library as <library>.json, and as a comment above each table.

The CCS variant adds, with the same NLDM tables:
  output current      one vector per (S_in, C_load) of CCS_SLEWS x CCS_LOADS: a
                      triangle from 0 up to a peak and back to 0, so its charge
                      (the trapezoid sum) is exactly C_load * VDD (pC; mA * ns),
                      negative for a falling output
  receiver cap        pin level: r = a + b * S_in (pF), 1-D; arc level (timing
                      groups): r = a + b * S_in + c * C_load
  driver waveforms    t = k * v * S_in / 0.6 (the 20-80 % ramp), k = 1 for the
                      default and 0.8 for "ramp_sharp"

The OCV variant adds, with the same NLDM tables:
  LVF sigma           each table's coefficients times LVF_SCALE (cell_fall has
                      separate early and late tables); INV_X2 also has moment
                      tables (mean shift, std dev, skewness) of cell_rise
  AOCV                late = 1 + l_d / depth + l_x * distance_um,
                      early = 1 - e_d / depth - e_x * distance_um (AOCV below),
                      scalar tables and a distance-only group for LVF sigma

The noise variant adds, with the same NLDM tables (voltages in V, currents mA):
  CCSN stages         a ccsn_first_stage on every input pin and a ccsn_last_stage
                      on every output pin with arcs; XOR2_X1's A arc has two
                      timing-level first stages (when B, when !B); NAND2_X1 has
                      input_ccb/output_ccb groups referenced by its arcs
  dc_current          i = i0 + gi * V_in + go * V_out (NOISE_DC by stage)
  output_voltage      one vector per (S_in, C_load) of CCS_SLEWS x CCS_LOADS,
                      from 0.5 * S_in over S_in + 5 * C_load: a ramp V * f
                      (rising) or V * (1 - f) (falling) at NOISE_FRACTIONS f
  propagated_noise    one vector per (height, width, load) of NOISE_HEIGHTS x
                      NOISE_WIDTHS x NOISE_LOADS: a triangle at times
                      w * NOISE_PULSE_TIMES of peak p = 0.5 * h - 5 * C_load,
                      p * shape (low) or V - p * shape (high)
  noise immunity      h = a + b * width + c * C_load on combinational arcs
  propagated (legacy) v = a + b * width + c * height + d * C_load
  steady state        I-V: high i = g * (v - V), low i = g * v, tristate
                      i = g * v; steady_state_resistance_* (kohm) per region;
                      TIEHI/TIELO have a tied_off timing group
  hyperbolic noise    INV_X1's A (high, low) and INV_X2's A (above_high,
                      below_low): height, area and width coefficients

The multi-voltage variant adds, with the same NLDM tables, a second supply
(MV_VOLTAGES: VDD 0.9 V and VDDL 0.7 V, a backup VDDB and wells) and the cells
of mv_cells(): level shifters up (LH) and down (HL), an enable level shifter,
isolation and clock-isolation cells on a backup supply, a coarse-grain header
switch, a retention flip-flop, an always-on buffer and an inverter with
back-bias pins. Every cell names its rails (related_power_pin and so on).

Usage: gen_liberty.py [--out DIR]   (default: ../data/liberty next to this file)

Later issues add variants (CCS, LVF, AOCV, noise, other voltages and
thresholds); add each as a new Variant below, never by changing an existing
library's values.
"""

import argparse
import json
import os
from dataclasses import dataclass, field

SLEWS = [0.01, 0.05, 0.1, 0.2, 0.5]          # ns
LOADS = [0.001, 0.005, 0.01, 0.05, 0.1]      # pF
CONSTRAINT_SLEWS = [0.01, 0.1, 0.5]          # ns
CCS_SLEWS = [0.01, 0.1, 0.5]                 # ns
CCS_LOADS = [0.001, 0.01, 0.1]               # pF
CCS_FRACTIONS = [0, 0.1, 0.25, 0.4, 0.55, 0.7, 0.85, 1.0]   # of a vector's width; the peak is at 0.4
CCS_PEAK = 0.4
NORMALIZED_VOLTAGES = [0, 0.2, 0.4, 0.6, 0.8, 1]
WAVEFORMS = (("", 1.0), ("ramp_sharp", 0.8))  # driver_waveform_name, k
# Receiver capacitance (a / pin capacitance, b in pF/ns) by table.
RECEIVER = {"receiver_capacitance1_rise": (0.95, 0.001), "receiver_capacitance1_fall": (0.93, 0.001),
            "receiver_capacitance2_rise": (1.05, 0.002), "receiver_capacitance2_fall": (1.07, 0.002)}
ARC_RECEIVER_C = 0.01                        # arc level: c, pF/pF

# LVF: sigma = scale * nominal coefficients, by table (and sigma_type).
LVF_SCALE = {("cell_rise", None): 0.05, ("cell_fall", "early"): 0.04, ("cell_fall", "late"): 0.06,
             ("rise_transition", None): 0.03, ("fall_transition", None): 0.03,
             ("rise_constraint", None): 0.02, ("fall_constraint", None): 0.02}
MOMENT_SCALE = {"mean_shift": 0.01, "std_dev": 0.05, "skewness": 0.02}
MOMENT_CELLS = {"INV_X2"}
AOCV_DEPTHS = [1, 2, 4, 8]
AOCV_DISTANCES = [0, 100, 1000]              # um (the default distance_unit)
# AOCV groups: name -> tables of (template, rf_type, derate_type, path_type, (d, x) or scalar value).
AOCV = {
    "aocv_default": [("aocv_2d", "rise_and_fall", "late", "data", (0.1, 0.00005)),
                     ("aocv_2d", "rise_and_fall", "early", "data", (0.08, 0.00004)),
                     ("aocv_depth", "rise_and_fall", "late", "clock", (0.05, 0)),
                     ("aocv_depth", "rise_and_fall", "early", "clock", (0.04, 0))],
    "aocv_slow": [("scalar", "rise", "late", "clock_and_data", 1.15),
                  ("aocv_2d", "rise_and_fall", "late", "clock_and_data", (0.2, 0.0001)),
                  ("aocv_2d", "rise_and_fall", "early", "clock_and_data", (0.16, 0.00008))],
    "lvf_distance": [("aocv_distance", "rise_and_fall", "late", "clock_and_data", (0, 0.0002)),
                     ("aocv_distance", "rise_and_fall", "early", "clock_and_data", (0, 0.0001))],
}
# A cell's own group (applies to that cell only).
AOCV_CELL = {"INV_X2": {"aocv_local": [("scalar", "rise_and_fall", "late", "clock_and_data", 1.05),
                                       ("scalar", "rise_and_fall", "early", "clock_and_data", 0.95)]}}
OCV_CELL_ATTRS = {"BUF_X1": ["ocv_derate_group : aocv_slow"], "INV_X2": ["ocv_derate_group : aocv_local"],
                  "AOI21_X1": ["ocv_arc_depth : 2"]}
OCV_ARC_ATTRS = {("MUX2_X1", "S"): ["ocv_arc_depth : 0.5"]}

# Noise (CCSN and legacy).
NOISE_DC_VOLTAGES = [0, 0.3, 0.6, 0.9]       # V, input and output
NOISE_DC = {"first": (0.05, -0.2, -0.4), "last": (0.5, -0.6, -1.0)}   # (i0, gi, go): mA, mA/V
NOISE_FRACTIONS = [0, 0.25, 0.5, 0.75, 1]
NOISE_HEIGHTS = [0.2, 0.4]                   # V
NOISE_WIDTHS = [0.05, 0.2]                   # ns
NOISE_LOADS = [0.001, 0.01]                  # pF
NOISE_PULSE_TIMES = [0, 0.5, 1, 1.5, 2]      # of the width
NOISE_PULSE_SHAPE = [0, 0.5, 1, 0.5, 0]
NOISE_MILLER = (0.1, 0.12)                   # miller_cap_rise/fall per pin capacitance
IMMUNITY_WIDTHS = [0.05, 0.1, 0.5, 1]        # ns
IMMUNITY = {"high": (0.5, -0.1, 1.0), "low": (0.45, -0.1, 1.0),
            "above_high": (0.3, -0.05, 0.5), "below_low": (0.28, -0.05, 0.5)}
PROPAGATION_WIDTHS = [0.05, 0.5]             # ns
PROPAGATION_HEIGHTS = [0.1, 0.5]             # V
PROPAGATION_LOADS = [0.001, 0.1]             # pF
PROPAGATION = {"height_high": (0.0, 0.1, 0.5, -1.0), "height_low": (0.0, 0.1, 0.45, -1.0),
               "width_high": (0.01, 1.2, 0.05, 0.5), "width_low": (0.01, 1.1, 0.05, 0.5)}
IV_VOLTAGES = [-0.1, 0, 0.45, 0.9, 1.0]      # V
IV = {"high": -2.0, "low": 2.0, "tristate": 0.001}   # mA/V
RESISTANCE = {"high": 1.2, "low": 1.0, "above_high": 0.5, "below_low": 0.5}   # kohm
HYPERBOLIC = {("INV_X1", "A"): {"high": (0.3, 0.09, 0.02), "low": (0.28, 0.08, 0.02)},
              ("INV_X2", "A"): {"above_high": (0.2, 0.05, 0.01), "below_low": (0.2, 0.05, 0.01)}}
NOISE_CCB_CELL = "NAND2_X1"


def num(x):
    """A value as Liberty text, rounded to 9 decimal places (so float noise such
    as 2e-19 for 0 never reaches the file); tests compare within 1e-9."""
    x = round(x, 9)
    text = f"{x:.9g}"
    return "0" if text in ("-0", "0") else text


@dataclass
class Arc:
    related: str
    sense: str                      # positive_unate | negative_unate | non_unate
    kind: str = "combinational"     # Liberty timing_type
    # (a, b, c) per table; None leaves the table out.
    cell_rise: tuple = None
    cell_fall: tuple = None
    rise_transition: tuple = None
    fall_transition: tuple = None
    rise_constraint: tuple = None
    fall_constraint: tuple = None
    three_state: bool = False


@dataclass
class Pin:
    name: str
    direction: str
    capacitance: float = 0.0
    function: str = None
    attrs: list = field(default_factory=list)   # extra "name : value" lines
    arcs: list = field(default_factory=list)
    max_capacitance: float = None
    ccs_attrs: list = field(default_factory=list)   # extra lines in the CCS variant only
    rails: tuple = None                             # (power, ground) when not the cell's pg


@dataclass
class Cell:
    name: str
    area: float
    pins: list
    groups: list = field(default_factory=list)  # ff/latch/... group text
    attrs: list = field(default_factory=list)
    pg: tuple = ("VDD", "VSS")
    pg_groups: list = None    # [(name, [attr lines])]: replaces the default pg_pins


def comb(related, sense, k):
    """A combinational arc whose coefficients come from k (an int seed)."""
    return Arc(related, sense,
               cell_rise=(0.020 + 0.003 * k, 0.20 + 0.01 * k, 2.0 + 0.1 * k),
               cell_fall=(0.018 + 0.003 * k, 0.15 + 0.01 * k, 1.6 + 0.1 * k),
               rise_transition=(0.010 + 0.002 * k, 0.10 + 0.005 * k, 4.0 + 0.2 * k),
               fall_transition=(0.008 + 0.002 * k, 0.08 + 0.005 * k, 3.0 + 0.2 * k))


def constraint(related, kind, a):
    return Arc(related, "non_unate", kind=kind,
               rise_constraint=(a, 0.10, 0.20), fall_constraint=(a + 0.005, 0.12, 0.18))


def out(name, function, arcs, cap_max=0.1, attrs=None):
    return Pin(name, "output", function=function, arcs=arcs, max_capacitance=cap_max, attrs=attrs or [])


def inp(name, cap, arcs=None, attrs=None):
    return Pin(name, "input", capacitance=cap, arcs=arcs or [], attrs=attrs or [])


MV_VOLTAGES = {"VDD": 0.9, "VDDL": 0.7, "VDDB": 0.9, "VSS": 0, "VNW": 0.9, "VPW": 0}


def pg(name, pg_type, voltage=None, *extra):
    return (name, [f"voltage_name : {voltage or name}", f"pg_type : {pg_type}"] + list(extra))


def mv_cells():
    """The multi-voltage variant's own cells."""
    std = [pg("VDD", "primary_power"), pg("VSS", "primary_ground")]
    backup = [pg("VDD", "primary_power"), pg("VDDB", "backup_power"), pg("VSS", "primary_ground")]
    result = []

    def shifter(name, kind, low_in, k, enable=False):
        src, dst = ("VDDL", "VDD") if low_in else ("VDD", "VDDL")
        v_in, v_out = MV_VOLTAGES[src], MV_VOLTAGES[dst]
        a = inp("A", 0.002, attrs=[f"input_signal_level : {src}", "level_shifter_data_pin : true"])
        a.rails = (src, "VSS")
        pins = [a]
        function = "A"
        arcs = [comb("A", "positive_unate", k)]
        if enable:
            en = inp("EN", 0.002, attrs=["level_shifter_enable_pin : true"])
            en.rails = (dst, "VSS")
            pins.append(en)
            function = "A & EN"
            arcs.append(comb("EN", "positive_unate", k + 1))
        z = out("Z", function, arcs, attrs=[f"output_signal_level : {dst}"])
        z.rails = (dst, "VSS")
        pins.append(z)
        main = "std_cell_main_rail : true"
        groups = [pg(src, "primary_power"), pg(dst, "primary_power", None, main), pg("VSS", "primary_ground")]
        attrs = ["is_level_shifter : true", f"level_shifter_type : {kind}",
                 f"input_voltage_range ({num(v_in - 0.1)}, {num(v_in + 0.1)})",
                 f"output_voltage_range ({num(v_out - 0.1)}, {num(v_out + 0.1)})"]
        return Cell(name, 3.0, pins, attrs=attrs, pg_groups=groups)

    result.append(shifter("LSLH_MV_X1", "LH", True, 30))
    result.append(shifter("LSHL_MV_X1", "HL", False, 31))
    result.append(shifter("LSLHEN_MV_X1", "LH", True, 32, enable=True))

    iso_a = inp("A", 0.002, attrs=["isolation_cell_data_pin : true"])
    iso_en = inp("ISO", 0.0022, attrs=["isolation_cell_enable_pin : true"])
    iso_en.rails = ("VDDB", "VSS")
    iso_z = out("Z", "A & !ISO", [comb("A", "positive_unate", 34), comb("ISO", "negative_unate", 35)],
                attrs=['power_down_function : "!VDDB + VSS"'])
    iso_z.rails = ("VDDB", "VSS")
    result.append(Cell("ISO_MV_X1", 2.0, [iso_a, iso_en, iso_z], attrs=["is_isolation_cell : true"], pg_groups=backup))

    ck = inp("CK", 0.002, attrs=["clock : true", "clock_isolation_cell_clock_pin : true"])
    ck_en = inp("EN", 0.002, attrs=["isolation_cell_enable_pin : true"])
    result.append(Cell("CKISO_MV_X1", 2.0, [ck, ck_en, out("GCK", "CK & EN", [comb("CK", "positive_unate", 36),
                                                                          comb("EN", "positive_unate", 37)])],
                       attrs=["is_isolation_cell : true", "is_clock_isolation_cell : true"], pg_groups=std))

    sleep = inp("SLEEP", 0.003, attrs=["switch_pin : true"])
    header_groups = [pg("VDD", "primary_power"), pg("VSS", "primary_ground"),
                     pg("VVDD", "internal_power", "VDD", "direction : output", 'switch_function : "SLEEP"',
                        'pg_function : "VDD"')]
    result.append(Cell("HEADER_MV_X1", 4.0, [sleep], attrs=["switch_cell_type : coarse_grain"], pg_groups=header_groups))

    clk_to_q = Arc("CK", "non_unate", kind="rising_edge",
                   cell_rise=(0.09, 0.12, 2.2), cell_fall=(0.08, 0.10, 1.8),
                   rise_transition=(0.012, 0.05, 4.2), fall_transition=(0.010, 0.05, 3.2))
    save = inp("SAVE", 0.0015, attrs=["retention_pin (save, 0)"])
    save.rails = ("VDDB", "VSS")
    restore = inp("RESTORE", 0.0015, attrs=["retention_pin (restore, 0)"])
    restore.rails = ("VDDB", "VSS")
    result.append(Cell("RDFF_MV_X1", 6.0, [
        inp("D", 0.0015, [constraint("CK", "setup_rising", 0.05), constraint("CK", "hold_rising", -0.01)]),
        inp("CK", 0.0018, attrs=["clock : true"]), save, restore, out("Q", "IQ", [clk_to_q]),
    ], groups=['ff (IQ, IQN) {\n      clocked_on : "CK";\n      next_state : "D";\n    }'],
        attrs=["retention_cell : rdff"], pg_groups=backup))

    ao_a = inp("A", 0.002)
    ao_a.rails = ("VDDB", "VSS")
    ao_z = out("Z", "A", [comb("A", "positive_unate", 38)], attrs=["always_on : true"])
    ao_z.rails = ("VDDB", "VSS")
    result.append(Cell("AOBUF_MV_X1", 2.0, [ao_a, ao_z], attrs=["always_on : true"], pg_groups=backup))

    bias = 'related_bias_pin : "VNW VPW"'
    bb_groups = [pg("VDD", "primary_power", None, 'related_bias_pin : "VNW"'),
                 pg("VSS", "primary_ground", None, 'related_bias_pin : "VPW"'),
                 pg("VNW", "nwell"), pg("VPW", "pwell")]
    result.append(Cell("INVBB_MV_X1", 1.0, [inp("A", 0.002, attrs=[bias]),
                                            out("Z", "!A", [comb("A", "negative_unate", 39)], attrs=[bias])],
                       pg_groups=bb_groups))
    return result


def cells():
    result = []
    for drive, k in (("X1", 0), ("X2", 1)):
        result.append(Cell(f"INV_{drive}", 1.0 + k, [inp("A", 0.002 * (1 + k)), out("Z", "!A", [comb("A", "negative_unate", 1 + 4 * k)])]))
        result.append(Cell(f"BUF_{drive}", 1.5 + k, [inp("A", 0.002 * (1 + k)), out("Z", "A", [comb("A", "positive_unate", 2 + 4 * k)])]))
    ckbuf_a = inp("A", 0.0025)
    ckbuf_a.ccs_attrs = ["driver_waveform_rise : ramp_sharp", "driver_waveform_fall : ramp_sharp"]
    result.append(Cell("CKBUF_X1", 1.5, [ckbuf_a, out("Z", "A", [comb("A", "positive_unate", 3)])]))
    result.append(Cell("NAND2_X1", 1.5, [inp("A", 0.0021), inp("B", 0.0023),
                                         out("Z", "!(A & B)", [comb("A", "negative_unate", 5), comb("B", "negative_unate", 6)])]))
    result.append(Cell("NOR2_X1", 1.5, [inp("A", 0.0022), inp("B", 0.0024),
                                        out("Z", "!(A | B)", [comb("A", "negative_unate", 7), comb("B", "negative_unate", 8)])]))
    result.append(Cell("AOI21_X1", 2.0, [inp("A1", 0.0021), inp("A2", 0.0022), inp("B", 0.0023),
                                         out("Z", "!((A1 & A2) | B)", [comb("A1", "negative_unate", 9), comb("A2", "negative_unate", 10),
                                                                     comb("B", "negative_unate", 11)])]))
    result.append(Cell("MUX2_X1", 3.0, [inp("I0", 0.0020), inp("I1", 0.0020), inp("S", 0.0030),
                                        out("Z", "(I0 & !S) | (I1 & S)", [comb("I0", "positive_unate", 12), comb("I1", "positive_unate", 13),
                                                                          comb("S", "non_unate", 14)])]))
    result.append(Cell("XOR2_X1", 3.0, [inp("A", 0.0030), inp("B", 0.0031),
                                        out("Z", "A ^ B", [comb("A", "non_unate", 15), comb("B", "non_unate", 16)])]))

    tbuf_en = comb("EN", "negative_unate", 18)
    tbuf_en.kind = "three_state_enable"
    tbuf_dis = Arc("EN", "positive_unate", kind="three_state_disable",
                   cell_rise=(0.03, 0.1, 0.0), cell_fall=(0.03, 0.1, 0.0))
    result.append(Cell("TBUF_X1", 2.5, [inp("A", 0.0020), inp("EN", 0.0025),
                                        out("Z", "A", [comb("A", "positive_unate", 17), tbuf_en, tbuf_dis],
                                            attrs=['three_state : "!EN"'])]))

    clk_to_q = lambda k: Arc("CK", "non_unate", kind="rising_edge",
                             cell_rise=(0.08 + 0.01 * k, 0.12, 2.2), cell_fall=(0.07 + 0.01 * k, 0.10, 1.8),
                             rise_transition=(0.012, 0.05, 4.2), fall_transition=(0.010, 0.05, 3.2))
    result.append(Cell("DFF_X1", 4.5, [
        inp("D", 0.0015, [constraint("CK", "setup_rising", 0.040), constraint("CK", "hold_rising", -0.010)]),
        inp("CK", 0.0018, attrs=["clock : true"]),
        out("Q", "IQ", [clk_to_q(0)]),
    ], groups=['ff (IQ, IQN) {\n      clocked_on : "CK";\n      next_state : "D";\n    }']))

    clear_arc = Arc("RN", "positive_unate", kind="clear",
                    cell_fall=(0.06, 0.10, 1.9), fall_transition=(0.010, 0.05, 3.2))
    result.append(Cell("DFFR_X1", 5.5, [
        inp("D", 0.0015, [constraint("CK", "setup_rising", 0.045), constraint("CK", "hold_rising", -0.008)]),
        inp("CK", 0.0018, attrs=["clock : true"]),
        inp("RN", 0.0016, [constraint("CK", "recovery_rising", 0.030), constraint("CK", "removal_rising", 0.020)]),
        out("Q", "IQ", [clk_to_q(1), clear_arc]),
    ], groups=['ff (IQ, IQN) {\n      clocked_on : "CK";\n      next_state : "D";\n      clear : "!RN";\n    }']))

    d_to_q = comb("D", "positive_unate", 19)
    g_to_q = Arc("G", "positive_unate", kind="rising_edge",
                 cell_rise=(0.07, 0.12, 2.1), cell_fall=(0.065, 0.10, 1.7),
                 rise_transition=(0.012, 0.05, 4.2), fall_transition=(0.010, 0.05, 3.2))
    result.append(Cell("LATCH_X1", 4.0, [
        inp("D", 0.0015, [constraint("G", "setup_falling", 0.035), constraint("G", "hold_falling", -0.005)]),
        inp("G", 0.0018, attrs=["clock : true"]),
        out("Q", "IQ", [d_to_q, g_to_q]),
    ], groups=['latch (IQ, IQN) {\n      enable : "G";\n      data_in : "D";\n    }']))

    result.append(Cell("ICG_X1", 5.0, [
        inp("CK", 0.0020, attrs=["clock : true", "clock_gate_clock_pin : true"]),
        inp("E", 0.0015, [constraint("CK", "setup_rising", 0.030), constraint("CK", "hold_rising", 0.005)],
            attrs=["clock_gate_enable_pin : true"]),
        out("GCK", None, [comb("CK", "positive_unate", 20)],
            attrs=['state_function : "CK & IQ"', "clock_gate_out_pin : true"]),
    ], groups=['latch (IQ, IQN) {\n      enable : "!CK";\n      data_in : "E";\n    }'],
        attrs=["clock_gating_integrated_cell : latch_posedge"]))

    result.append(Cell("TIEHI_X1", 1.0, [out("Z", "1", [])]))
    result.append(Cell("TIELO_X1", 1.0, [out("Z", "0", [])]))
    result.append(Cell("LSLH_X1", 3.0, [inp("A", 0.0020), out("Z", "A", [comb("A", "positive_unate", 21)])],
                       attrs=["is_level_shifter : true", "level_shifter_type : LH"]))
    result.append(Cell("ISO_X1", 2.0, [inp("A", 0.0020), inp("ISO", 0.0022, attrs=["isolation_cell_enable_pin : true"]),
                                       out("Z", "A & !ISO", [comb("A", "positive_unate", 22), comb("ISO", "negative_unate", 23)])],
                       attrs=["is_isolation_cell : true"]))
    result.append(Cell("AOBUF_X1", 2.0, [inp("A", 0.0020), out("Z", "A", [comb("A", "positive_unate", 24)])],
                       attrs=["always_on : true"]))
    return result


def table(name, template, coeffs, index1, index2):
    a, b, c = (round(v, 9) for v in coeffs)
    rows = [", ".join(num(a + b * x + c * y) for y in index2) for x in index1]
    body = ", \\\n            ".join(f'"{r}"' for r in rows)
    return (f"        /* {name} = {num(a)} + {num(b)} * index_1 + {num(c)} * index_2 */\n"
            f"        {name} ({template}) {{\n"
            f"          values ( \\\n            {body} \\\n          );\n"
            f"        }}\n")


TABLES = ("cell_rise", "cell_fall", "rise_transition", "fall_transition", "rise_constraint", "fall_constraint")


def delay(coeffs, s, c):
    a, b, k = coeffs
    return a + b * s + k * c


def ccs_vector(coeffs, s, c, voltage, sign):
    """One output current vector: (reference_time, times, currents)."""
    d = delay(coeffs, s, c)
    reference = 0.5 * s
    start = reference + 0.3 * d
    width = 2.0 * d
    peak = sign * 2.0 * c * voltage / width
    times = [start + f * width for f in CCS_FRACTIONS]
    currents = [peak * (f / CCS_PEAK if f <= CCS_PEAK else (1 - f) / (1 - CCS_PEAK)) for f in CCS_FRACTIONS]
    return reference, times, currents


def ccs_table(name, coeffs, voltage, sign):
    text = f"        /* {name}: triangles of charge index_2 * {num(voltage)} */\n        {name} () {{\n"
    for s in CCS_SLEWS:
        for c in CCS_LOADS:
            reference, times, currents = ccs_vector(coeffs, s, c, voltage, sign)
            text += (f"          vector (ccs_current) {{\n"
                     f"            reference_time : {num(reference)};\n"
                     f'            index_1 ("{num(s)}");\n'
                     f'            index_2 ("{num(c)}");\n'
                     f'            index_3 ("{", ".join(num(t) for t in times)}");\n'
                     f'            values ("{", ".join(num(i) for i in currents)}");\n'
                     f"          }}\n")
    return text + "        }\n"


def receiver_table_1d(name, a, b, indent):
    values = ", ".join(num(a + b * s) for s in SLEWS)
    return (f"{indent}/* {name} = {num(a)} + {num(b)} * index_1 */\n"
            f"{indent}{name} (receiver_5) {{\n{indent}  values (\"{values}\");\n{indent}}}\n")


def aocv_factor(derate_type, coeffs, depth, distance):
    d, x = coeffs
    return 1 + d / depth + x * distance if derate_type == "late" else 1 - d / depth - x * distance


def aocv_group(name, tables, indent):
    text = f"{indent}ocv_derate ({name}) {{\n"
    for template, rf, derate, path, value in tables:
        text += (f"{indent}  ocv_derate_factors ({template}) {{\n"
                 f"{indent}    rf_type : {rf};\n{indent}    derate_type : {derate};\n{indent}    path_type : {path};\n")
        if template == "scalar":
            text += f'{indent}    values ("{num(value)}");\n'
        elif template == "aocv_2d":
            rows = ", ".join('"' + ", ".join(num(aocv_factor(derate, value, dep, dis)) for dis in AOCV_DISTANCES) + '"'
                             for dep in AOCV_DEPTHS)
            text += f"{indent}    values ({rows});\n"
        elif template == "aocv_depth":
            text += f'{indent}    values ("{", ".join(num(aocv_factor(derate, value, dep, 0)) for dep in AOCV_DEPTHS)}");\n'
        else:
            text += f'{indent}    values ("{", ".join(num(aocv_factor(derate, value, 1e30, dis)) for dis in AOCV_DISTANCES)}");\n'
        text += f"{indent}  }}\n"
    return text + f"{indent}}}\n"


def dc_current(stage, indent):
    i0, gi, go = NOISE_DC[stage]
    rows = ", ".join('"' + ", ".join(num(i0 + gi * vi + go * vo) for vo in NOISE_DC_VOLTAGES) + '"' for vi in NOISE_DC_VOLTAGES)
    return (f"{indent}/* dc_current = {num(i0)} + {num(gi)} * index_1 + {num(go)} * index_2 */\n"
            f"{indent}dc_current (ccsn_dc) {{\n{indent}  values ({rows});\n{indent}}}\n")


def output_voltage_vector(s, c, voltage, rising):
    start, width = 0.5 * s, s + 5 * c
    times = [start + f * width for f in NOISE_FRACTIONS]
    volts = [voltage * (f if rising else 1 - f) for f in NOISE_FRACTIONS]
    return times, volts


def propagated_noise_vector(h, w, c, voltage, high):
    p = 0.5 * h - 5 * c
    times = [w * t for t in NOISE_PULSE_TIMES]
    volts = [voltage - p * k if high else p * k for k in NOISE_PULSE_SHAPE]
    return times, volts


def vector_text(template, indexes, times, values, indent):
    text = f"{indent}  vector ({template}) {{\n"
    for i, x in enumerate(indexes):
        text += f'{indent}    index_{i + 1} ("{num(x)}");\n'
    text += (f'{indent}    index_{len(indexes) + 1} ("{", ".join(num(t) for t in times)}");\n'
             f'{indent}    values ("{", ".join(num(v) for v in values)}");\n{indent}  }}\n')
    return text


def ccsn_stage(group, stage, attrs, voltage, propagated, indent):
    text = f"{indent}{group} {{\n"
    for a in attrs:
        text += f"{indent}  {a};\n"
    text += dc_current(stage, indent + "  ")
    for name, rising in (("output_voltage_rise", True), ("output_voltage_fall", False)):
        text += f"{indent}  {name} () {{\n"
        for s in CCS_SLEWS:
            for c in CCS_LOADS:
                times, volts = output_voltage_vector(s, c, voltage, rising)
                text += vector_text("ccsn_ov", (s, c), times, volts, indent + "  ")
        text += f"{indent}  }}\n"
    if propagated:
        for name, high in (("propagated_noise_high", True), ("propagated_noise_low", False)):
            text += f"{indent}  {name} () {{\n"
            for h in NOISE_HEIGHTS:
                for w in NOISE_WIDTHS:
                    for c in NOISE_LOADS:
                        times, volts = propagated_noise_vector(h, w, c, voltage, high)
                        text += vector_text("ccsn_pn", (h, w, c), times, volts, indent + "  ")
            text += f"{indent}  }}\n"
    return text + f"{indent}}}\n"


def table_3d(name, template, coeffs, index1, index2, index3):
    a, b, c, d = coeffs
    rows = ", ".join('"' + ", ".join(num(a + b * x + c * y + d * z) for z in index3) + '"' for x in index1 for y in index2)
    return (f"        /* {name} = {num(a)} + {num(b)} * index_1 + {num(c)} * index_2 + {num(d)} * index_3 */\n"
            f"        {name} ({template}) {{\n          values ({rows});\n        }}\n")


def iv_table(region, voltage, indent="        "):
    g = IV[region]
    values = ", ".join(num(g * (v - voltage) if region == "high" else g * v) for v in IV_VOLTAGES)
    return f'{indent}steady_state_current_{region} (iv_5) {{\n{indent}  values ("{values}");\n{indent}}}\n'


def noise_arc_tables(arc, voltage):
    """The legacy noise data of a timing group."""
    text = ""
    if arc.kind == "combinational":
        for region, coeffs in IMMUNITY.items():
            text += table(f"noise_immunity_{region}", "noise_4x5", coeffs, IMMUNITY_WIDTHS, LOADS)
        for name, coeffs in PROPAGATION.items():
            text += table_3d(f"propagated_noise_{name}", "propagation_2x2x2", coeffs,
                             PROPAGATION_WIDTHS, PROPAGATION_HEIGHTS, PROPAGATION_LOADS)
        text += iv_table("high", voltage) + iv_table("low", voltage)
        text += "".join(f"        steady_state_resistance_{r} : {num(v)};\n" for r, v in RESISTANCE.items())
    elif arc.kind == "three_state_enable":
        text += iv_table("tristate", voltage)
    return text


def lvf_tables(arc, cell_name):
    text = ""
    for (name, sigma_type), scale in LVF_SCALE.items():
        coeffs = getattr(arc, name)
        if coeffs is None:
            continue
        scaled = tuple(scale * v for v in coeffs)
        template, i1, i2 = (("constraint_3x3", CONSTRAINT_SLEWS, CONSTRAINT_SLEWS) if "constraint" in name
                            else ("delay_5x5", SLEWS, LOADS))
        t = table("ocv_sigma_" + name, template, scaled, i1, i2)
        if sigma_type:
            t = t.replace(f"ocv_sigma_{name} ({template}) {{\n",
                          f"ocv_sigma_{name} ({template}) {{\n          sigma_type : {sigma_type};\n")
        text += t
    if cell_name in MOMENT_CELLS and arc.cell_rise is not None:
        for moment, scale in MOMENT_SCALE.items():
            text += table(f"ocv_{moment}_cell_rise", "delay_5x5", tuple(scale * v for v in arc.cell_rise), SLEWS, LOADS)
    return text


def write_arc(arc, variant=None, related_cap=None, cell_name=None):
    lines = ["      timing () {",
             f'        related_pin : "{arc.related}";',
             f"        timing_sense : {arc.sense};"]
    if arc.kind != "combinational":
        lines.append(f"        timing_type : {arc.kind};")
    if variant is not None and variant.noise and cell_name == NOISE_CCB_CELL:
        lines.append(f'        propagating_ccb ("{cell_name}_{arc.related}", "{cell_name}_Z");')
        if arc.related == "B":
            lines.append(f'        active_input_ccb ("{cell_name}_A");')
    if variant is not None and variant.ocv:
        lines += [f"        {a};" for a in OCV_ARC_ATTRS.get((cell_name, arc.related), [])]
    text = "\n".join(lines) + "\n"
    for name in TABLES:
        coeffs = getattr(arc, name)
        if coeffs is None:
            continue
        if "constraint" in name:
            text += table(name, "constraint_3x3", coeffs, CONSTRAINT_SLEWS, CONSTRAINT_SLEWS)
        else:
            text += table(name, "delay_5x5", coeffs, SLEWS, LOADS)
    if variant is not None and variant.ccs:
        if arc.cell_rise is not None and arc.rise_transition is not None:
            text += ccs_table("output_current_rise", arc.cell_rise, variant.voltage, 1)
        if arc.cell_fall is not None and arc.fall_transition is not None:
            text += ccs_table("output_current_fall", arc.cell_fall, variant.voltage, -1)
        if arc.kind == "combinational" and related_cap:
            for name, (a, b) in RECEIVER.items():
                text += table(name, "delay_5x5", (a * related_cap, b, ARC_RECEIVER_C), SLEWS, LOADS)
    if variant is not None and variant.ocv:
        text += lvf_tables(arc, cell_name)
    if variant is not None and variant.noise:
        text += noise_arc_tables(arc, variant.voltage)
        if cell_name == "XOR2_X1" and arc.related == "A":
            for when, inverting in (("B", "true"), ("!B", "false")):
                text += ccsn_stage("ccsn_first_stage ()", "first",
                                   ["is_needed : true", f"is_inverting : {inverting}", "stage_type : both", f'when : "{when}"'],
                                   variant.voltage, False, "        ")
    return text + "      }\n"


@dataclass
class Variant:
    file: str
    name: str
    voltage: float
    process: float = 1.0
    temperature: float = 25.0
    ccs: bool = False
    ocv: bool = False
    noise: bool = False
    mv: bool = False


VARIANTS = [Variant("sta_tt_0p9v_nldm", "sta_tt_0p9v", 0.9),
            Variant("sta_tt_0p9v_ccs", "sta_tt_0p9v_ccs", 0.9, ccs=True),
            Variant("sta_tt_0p9v_ocv", "sta_tt_0p9v_ocv", 0.9, ocv=True),
            Variant("sta_tt_0p9v_noise", "sta_tt_0p9v_noise", 0.9, noise=True),
            Variant("sta_tt_0p9v_mv", "sta_tt_0p9v_mv", 0.9, mv=True)]


def liberty(variant, all_cells):
    v = num(variant.voltage)
    supplies = MV_VOLTAGES if variant.mv else {"VDD": variant.voltage, "VSS": 0}
    voltage_maps = "".join(f"  voltage_map ({name}, {num(x)});\n" for name, x in supplies.items())
    head = f"""/* Synthetic library for STA's tests, written by tests/gen/gen_liberty.py.
   Do not edit: change the generator and run it again. Tables are closed forms;
   their coefficients are in {variant.file}.json and above each table. */
library ({variant.name}) {{
  delay_model : table_lookup;
  technology (cmos);
  revision : 1.0;
  time_unit : "1ns";
  voltage_unit : "1V";
  current_unit : "1mA";
  pulling_resistance_unit : "1kohm";
  leakage_power_unit : "1nW";
  capacitive_load_unit (1, pf);
  input_threshold_pct_rise : 50;
  input_threshold_pct_fall : 50;
  output_threshold_pct_rise : 50;
  output_threshold_pct_fall : 50;
  slew_lower_threshold_pct_rise : 20;
  slew_lower_threshold_pct_fall : 20;
  slew_upper_threshold_pct_rise : 80;
  slew_upper_threshold_pct_fall : 80;
  slew_derate_from_library : 1;
  nom_process : {num(variant.process)};
  nom_voltage : {v};
  nom_temperature : {num(variant.temperature)};
  default_max_transition : 0.5;
  default_fanout_load : 1;
  default_input_pin_cap : 0.002;
  default_output_pin_cap : 0;
  operating_conditions (typical) {{
    process : {num(variant.process)};
    voltage : {v};
    temperature : {num(variant.temperature)};
  }}
  default_operating_conditions : typical;
{voltage_maps}  lu_table_template (delay_5x5) {{
    variable_1 : input_net_transition;
    variable_2 : total_output_net_capacitance;
    index_1 ("{', '.join(num(s) for s in SLEWS)}");
    index_2 ("{', '.join(num(c) for c in LOADS)}");
  }}
  lu_table_template (constraint_3x3) {{
    variable_1 : related_pin_transition;
    variable_2 : constrained_pin_transition;
    index_1 ("{', '.join(num(s) for s in CONSTRAINT_SLEWS)}");
    index_2 ("{', '.join(num(s) for s in CONSTRAINT_SLEWS)}");
  }}
"""
    if variant.ccs:
        head += f"""  output_current_template (ccs_current) {{
    variable_1 : input_net_transition;
    variable_2 : total_output_net_capacitance;
    variable_3 : time;
  }}
  lu_table_template (receiver_5) {{
    variable_1 : input_net_transition;
    index_1 ("{', '.join(num(s) for s in SLEWS)}");
  }}
  lu_table_template (driver_waveform_5x6) {{
    variable_1 : input_net_transition;
    variable_2 : normalized_voltage;
    index_1 ("{', '.join(num(s) for s in SLEWS)}");
    index_2 ("{', '.join(num(v) for v in NORMALIZED_VOLTAGES)}");
  }}
"""
        for name, k in WAVEFORMS:
            rows = ", \\\n      ".join('"' + ", ".join(num(k * v * s / 0.6) for v in NORMALIZED_VOLTAGES) + '"' for s in SLEWS)
            head += f"  /* t = {num(k)} * index_2 * index_1 / 0.6 */\n  normalized_driver_waveform (driver_waveform_5x6) {{\n"
            if name:
                head += f"    driver_waveform_name : {name};\n"
            head += f"    values ( \\\n      {rows} \\\n    );\n  }}\n"
    if variant.ocv:
        head += f"""  default_ocv_derate_group : aocv_default;
  default_ocv_derate_distance_group : lvf_distance;
  ocv_arc_depth : 1;
  ocv_table_template (aocv_depth) {{
    variable_1 : path_depth;
    index_1 ("{', '.join(num(d) for d in AOCV_DEPTHS)}");
  }}
  ocv_table_template (aocv_2d) {{
    variable_1 : path_depth;
    variable_2 : path_distance;
    index_1 ("{', '.join(num(d) for d in AOCV_DEPTHS)}");
    index_2 ("{', '.join(num(d) for d in AOCV_DISTANCES)}");
  }}
  ocv_table_template (aocv_distance) {{
    variable_1 : path_distance;
    index_1 ("{', '.join(num(d) for d in AOCV_DISTANCES)}");
  }}
"""
        for name, tables in AOCV.items():
            head += aocv_group(name, tables, "  ")
    if variant.noise:
        dc = ", ".join(num(x) for x in NOISE_DC_VOLTAGES)
        head += f"""  dc_current_template (ccsn_dc) {{
    variable_1 : input_voltage;
    variable_2 : output_voltage;
    index_1 ("{dc}");
    index_2 ("{dc}");
  }}
  output_voltage_template (ccsn_ov) {{
    variable_1 : input_net_transition;
    variable_2 : total_output_net_capacitance;
    variable_3 : time;
  }}
  propagated_noise_template (ccsn_pn) {{
    variable_1 : input_noise_height;
    variable_2 : input_noise_width;
    variable_3 : total_output_net_capacitance;
    variable_4 : time;
  }}
  noise_lut_template (noise_4x5) {{
    variable_1 : input_noise_width;
    variable_2 : total_output_net_capacitance;
    index_1 ("{', '.join(num(w) for w in IMMUNITY_WIDTHS)}");
    index_2 ("{', '.join(num(c) for c in LOADS)}");
  }}
  propagation_lut_template (propagation_2x2x2) {{
    variable_1 : input_noise_width;
    variable_2 : input_noise_height;
    variable_3 : total_output_net_capacitance;
    index_1 ("{', '.join(num(w) for w in PROPAGATION_WIDTHS)}");
    index_2 ("{', '.join(num(h) for h in PROPAGATION_HEIGHTS)}");
    index_3 ("{', '.join(num(c) for c in PROPAGATION_LOADS)}");
  }}
  iv_lut_template (iv_5) {{
    variable_1 : iv_output_voltage;
    index_1 ("{', '.join(num(v) for v in IV_VOLTAGES)}");
  }}
"""
    body = ""
    for cell in all_cells:
        body += f"  cell ({cell.name}) {{\n    area : {num(cell.area)};\n"
        for attr in cell.attrs + (OCV_CELL_ATTRS.get(cell.name, []) if variant.ocv else []):
            body += f"    {attr};\n"
        if variant.ocv:
            for name, tables in AOCV_CELL.get(cell.name, {}).items():
                body += aocv_group(name, tables, "    ")
        if cell.pg_groups:
            for name, attrs in cell.pg_groups:
                body += f"    pg_pin ({name}) {{\n" + "".join(f"      {a};\n" for a in attrs) + "    }\n"
        else:
            body += (f"    pg_pin ({cell.pg[0]}) {{\n      voltage_name : {cell.pg[0]};\n      pg_type : primary_power;\n    }}\n"
                     f"    pg_pin ({cell.pg[1]}) {{\n      voltage_name : {cell.pg[1]};\n      pg_type : primary_ground;\n    }}\n")
        for group in cell.groups:
            body += f"    {group}\n"
        for pin in cell.pins:
            body += f"    pin ({pin.name}) {{\n      direction : {pin.direction};\n"
            power, ground = pin.rails or cell.pg
            body += f"      related_power_pin : {power};\n      related_ground_pin : {ground};\n"
            if pin.direction == "input":
                body += f"      capacitance : {num(pin.capacitance)};\n"
            if pin.function is not None:
                body += f'      function : "{pin.function}";\n'
            if pin.max_capacitance is not None:
                body += f"      max_capacitance : {num(pin.max_capacitance)};\n"
            for attr in pin.attrs + (pin.ccs_attrs if variant.ccs else []):
                body += f"      {attr};\n"
            if variant.ccs and pin.direction == "input":
                body += "      receiver_capacitance () {\n"
                for name, (a, b) in RECEIVER.items():
                    body += receiver_table_1d(name, a * pin.capacitance, b, "        ")
                body += "      }\n"
            if variant.noise:
                body += noise_pin(cell, pin, variant.voltage)
            caps = {p.name: p.capacitance for p in cell.pins}
            for arc in pin.arcs:
                body += write_arc(arc, variant, caps.get(arc.related), cell.name)
            body += "    }\n"
        body += "  }\n"
    return head + body + "}\n"


def noise_pin(cell, pin, voltage):
    """A pin's CCSN stages, input_ccb/output_ccb, hyperbolic noise and (on a
    tie cell) its tied_off timing group."""
    text = ""
    if pin.direction == "input":
        rise, fall = (num(k * pin.capacitance) for k in NOISE_MILLER)
        text += ccsn_stage("ccsn_first_stage ()", "first",
                           ["is_needed : true", "is_inverting : true", "stage_type : both",
                            f"miller_cap_rise : {rise}", f"miller_cap_fall : {fall}"], voltage, True, "      ")
    elif pin.arcs:
        text += ccsn_stage("ccsn_last_stage ()", "last", ["is_needed : true", "is_inverting : false", "stage_type : both"],
                           voltage, False, "      ")
    if cell.name == NOISE_CCB_CELL:
        group = "input_ccb" if pin.direction == "input" else "output_ccb"
        text += ccsn_stage(f'{group} ("{cell.name}_{pin.name}")', "first" if pin.direction == "input" else "last",
                           ["is_needed : true", "is_inverting : true", f'related_ccb_node : "n_{pin.name.lower()}"'],
                           voltage, False, "      ")
    for region, (h, a, w) in HYPERBOLIC.get((cell.name, pin.name), {}).items():
        text += (f"      hyperbolic_noise_{region} () {{\n        height_coefficient : {num(h)};\n"
                 f"        area_coefficient : {num(a)};\n        width_coefficient : {num(w)};\n      }}\n")
    if cell.name in ("TIEHI_X1", "TIELO_X1"):
        region = "high" if cell.name == "TIEHI_X1" else "low"
        text += ("      timing () {\n        tied_off : true;\n" + iv_table(region, voltage) +
                 f"        steady_state_resistance_{region} : {num(RESISTANCE[region])};\n      }}\n")
    return text


def coefficients(all_cells, variant):
    result = {}
    for cell in all_cells:
        arcs = []
        for pin in cell.pins:
            for arc in pin.arcs:
                entry = {"from": arc.related, "to": pin.name, "timing_type": arc.kind, "timing_sense": arc.sense}
                for name in TABLES:
                    if getattr(arc, name) is not None:
                        entry[name] = [round(v, 9) for v in getattr(arc, name)]
                arcs.append(entry)
        result[cell.name] = {
            "pins": {p.name: {"direction": p.direction, "capacitance": p.capacitance} for p in cell.pins},
            "arcs": arcs,
        }
    data = {"slews_ns": SLEWS, "loads_pf": LOADS, "constraint_slews_ns": CONSTRAINT_SLEWS,
            "formula": "a + b * index_1 + c * index_2", "cells": result}
    if variant.ccs:
        data["ccs"] = {
            "slews_ns": CCS_SLEWS, "loads_pf": CCS_LOADS, "voltage": variant.voltage,
            "output_current": "a triangle per vector; charge = index_2 * voltage (pC), negative when falling",
            "receiver_capacitance": {name: {"a_per_pin_capacitance": a, "b": b} for name, (a, b) in RECEIVER.items()},
            "receiver_capacitance_formula": "pin: a * capacitance + b * index_1; arc: a * related capacitance + b * index_1 + c * index_2",
            "arc_receiver_c": ARC_RECEIVER_C,
            "driver_waveforms": {name or "default": k for name, k in WAVEFORMS},
            "driver_waveform_formula": "k * index_2 * index_1 / 0.6",
        }
    if variant.ocv:
        data["ocv"] = {
            "lvf_scale": {f"{name}/{sigma_type or 'early_and_late'}": scale for (name, sigma_type), scale in LVF_SCALE.items()},
            "lvf_formula": "sigma table = scale * the nominal table's (a, b, c)",
            "moment_scale": MOMENT_SCALE, "moment_cells": sorted(MOMENT_CELLS),
            "aocv_depths": AOCV_DEPTHS, "aocv_distances_um": AOCV_DISTANCES,
            "aocv_formula": "late: 1 + d / depth + x * distance_um; early: 1 - d / depth - x * distance_um; scalar: the value",
            "aocv_groups": {name: [list(t) for t in tables] for name, tables in AOCV.items()},
            "aocv_cell_groups": {cell: {name: [list(t) for t in tables] for name, tables in groups.items()}
                                 for cell, groups in AOCV_CELL.items()},
            "cell_attributes": OCV_CELL_ATTRS,
            "arc_attributes": {f"{c}/{r}": a for (c, r), a in OCV_ARC_ATTRS.items()},
        }
    if variant.mv:
        data["mv"] = {"voltages": MV_VOLTAGES, "cells": [c.name for c in mv_cells()]}
    if variant.noise:
        data["noise"] = {
            "voltage": variant.voltage, "dc_voltages": NOISE_DC_VOLTAGES,
            "dc_current": {k: list(v) for k, v in NOISE_DC.items()},
            "dc_current_formula": "i0 + gi * input_voltage + go * output_voltage (mA)",
            "output_voltage": {"slews_ns": CCS_SLEWS, "loads_pf": CCS_LOADS, "fractions": NOISE_FRACTIONS,
                               "formula": "times 0.5 * S + f * (S + 5 * C); rise V * f, fall V * (1 - f)"},
            "propagated_noise": {"heights_v": NOISE_HEIGHTS, "widths_ns": NOISE_WIDTHS, "loads_pf": NOISE_LOADS,
                                 "times": NOISE_PULSE_TIMES, "shape": NOISE_PULSE_SHAPE,
                                 "formula": "p = 0.5 * h - 5 * C; times w * t; low p * shape, high V - p * shape"},
            "miller_per_capacitance": list(NOISE_MILLER),
            "immunity": {"widths_ns": IMMUNITY_WIDTHS, "loads_pf": LOADS, "regions": {k: list(v) for k, v in IMMUNITY.items()},
                         "formula": "a + b * width + c * load (V)"},
            "propagation": {"widths_ns": PROPAGATION_WIDTHS, "heights_v": PROPAGATION_HEIGHTS, "loads_pf": PROPAGATION_LOADS,
                            "tables": {k: list(v) for k, v in PROPAGATION.items()},
                            "formula": "a + b * width + c * height + d * load (height V, width ns)"},
            "iv": {"voltages": IV_VOLTAGES, "g": IV, "formula": "high g * (v - V); low and tristate g * v (mA)"},
            "steady_state_resistance_kohm": RESISTANCE,
            "hyperbolic": {f"{c}/{p}": {r: list(v) for r, v in regions.items()} for (c, p), regions in HYPERBOLIC.items()},
            "ccb_cell": NOISE_CCB_CELL,
        }
    return data


def verilog_stubs(all_cells):
    text = ("// Verilog stubs of the synthetic library's cells (tests/gen/gen_liberty.py), so\n"
            "// read_verilog -netlist resolves them without LEF. Do not edit.\n")
    for cell in all_cells:
        ports = [p.name for p in cell.pins]
        text += f"\nmodule {cell.name} ({', '.join(ports)});\n"
        for pin in cell.pins:
            text += f"  {pin.direction} {pin.name};\n"
        text += "endmodule\n"
    return text


def write(path, text):
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--out", default=os.path.join(here, "..", "data", "liberty"))
    args = parser.parse_args()
    os.makedirs(args.out, exist_ok=True)
    all_cells = cells()
    for variant in VARIANTS:
        lib_cells = all_cells + (mv_cells() if variant.mv else [])
        write(os.path.join(args.out, variant.file + ".lib"), liberty(variant, lib_cells))
        write(os.path.join(args.out, variant.file + ".json"),
              json.dumps(coefficients(lib_cells, variant), indent=1, sort_keys=True) + "\n")
    write(os.path.join(args.out, "cells.v"), verilog_stubs(all_cells))


if __name__ == "__main__":
    main()
