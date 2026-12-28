#!/usr/bin/env python3
"""RES-02: does a library's CCS noise data say what comes out of a gate when a glitch goes in?

SKY130 has two libraries with that data. For each stage of a cell they have the current into its output by
the voltages of its input and output (dc_current), the capacitance between the two, a few output waveforms and a few
glitches with what comes out of them (propagated_noise). Here the first three make a model of the stage:

  (C + load + miller) dVout/dt = dc_current(Vin, Vout) + miller dVin/dt

with C the capacitance that gives the output waveforms best. A cell of two stages is two of those. Its outputs
are compared with ngspice's for the same inputs:

  glitches     triangles on a low and on a high input, by height, width at half the height, and load
  tables       the glitches of the propagated_noise tables, with what those say
  chains       glitches through four gates, handing on the waveform, or only its height and width as a triangle
  transitions  ramps, and transitions as long from 20 to 80 % which have a tail as behind a wire

  run      simulates the circuits with ngspice, --jobs at once; keeps the results in --work
  report   works out the model and prints how far off it is

Needs numpy, ngspice and what tools/fetch_pdk.sh sky130 sky130-extracted puts into STA_PDK_DIR.
"""

import argparse
import concurrent.futures
import json
import math
import os
import pathlib
import re
import statistics
import subprocess
import tempfile

import numpy

# Name: the section of the models, the temperature, the supply, how much slower than the fast one.
CORNERS = {"fast": ("ff", -40, 1.95, 1, "ff_n40C_1v95"), "slow": ("ss", -40, 1.60, 4, "ss_n40C_1v60")}
# The input, the other inputs' levels, the output, and whether it is the other way round.
CELLS = {"inv_1": ("A", {}, "Y", True), "inv_8": ("A", {}, "Y", True), "nand2_1": ("A", {"B": 1}, "Y", True), "nand4_1": ("A", {"B": 1, "C": 1, "D": 1}, "Y", True),
         "nor2_1": ("A", {"B": 0}, "Y", True), "nor4_1": ("A", {"B": 0, "C": 0, "D": 0}, "Y", True), "a21oi_1": ("A1", {"A2": 1, "B1": 0}, "Y", True),
         "buf_1": ("A", {}, "X", False), "buf_8": ("A", {}, "X", False), "clkbuf_1": ("A", {}, "X", False), "and2_0": ("A", {"B": 1}, "X", False), "or2_1": ("A", {"B": 0}, "X", False),
         "mux2_1": ("A0", {"A1": 0, "S": 0}, "X", False)}
HEIGHTS = [0.3, 0.4, 0.5, 0.6, 0.7, 0.85, 1.0]  # parts of the supply
WIDTHS = [0.05, 0.1, 0.2, 0.5, 2]  # ns, fast
LOADS = [2, 10, 30]  # fF
SLEWS = [0.05, 0.2, 0.8]  # ns from 20 to 80 %, fast
CHAINS = {"inv, nand, nor, inv": ["inv_1", "nand2_1", "nor2_1", "inv_1"], "buf, nand, and, inv": ["buf_1", "nand2_1", "and2_0", "inv_1"]}
WIRE = 3  # fF, on each net of a chain
PLACES = [0.2, 0.5, 0.8]


# --- What the library has ---


def group(text, start):
    """The text between the braces that open after start."""
    begin = text.index("{", start) + 1
    depth, at = 1, begin
    for brace in re.finditer(r"[{}]", text[begin:]):
        depth += 1 if brace[0] == "{" else -1
        if depth == 0:
            return text[begin:begin + brace.start()]
    raise ValueError("a group doesn't end")


def groups(text, name):
    """The groups of a name that aren't inside another one of the same name."""
    found, at = [], 0
    pattern = re.compile(rf"\b{name} ?\(([^)]*)\) ?{{")
    while match := pattern.search(text, at):
        inside = group(text, match.start())
        found.append((match[1].strip('" '), inside))
        at = match.end() + len(inside)
    return found


def numbers(text, name):
    return [float(x) for x in re.findall(r"[-+.\deE]+", re.search(rf"\b{name} ?\(([^)]*)\)", text)[1])]


class Stage:
    def __init__(self, text):
        current = groups(text, "dc_current")[0][1]
        self.vin, self.vout = (numpy.array(numbers(current, f"index_{i}")) for i in (1, 2))
        self.current = numpy.array(numbers(current, "values")).reshape(len(self.vin), len(self.vout))
        self.miller = [float(re.search(rf"miller_cap_{edge} : ([\d.eE+-]+)", text)[1]) for edge in ("fall", "rise")]
        self.waves = [[tuple(numbers(v, f"index_{i}") for i in (1, 2, 3)) + (numbers(v, "values"),) for _, v in groups(groups(text, f"output_voltage_{edge}")[0][1], "vector")] for edge in ("fall", "rise")]
        # By the output's level: the input's glitch, the load, the output's times and voltages.
        self.noise = [[(numbers(v, "index_1")[0], numbers(v, "index_2")[0], numbers(v, "index_3")[0], numbers(v, "index_4"), numbers(v, "values")) for _, v in groups(groups(text, f"propagated_noise_{level}")[0][1], "vector")] for level in ("low", "high")]
        self.own = [0.0, 0.0]

    def into(self, vin, vout):
        """The current into the output, linear between the table's points."""
        i = numpy.clip(numpy.searchsorted(self.vin, vin) - 1, 0, len(self.vin) - 2)
        j = numpy.clip(numpy.searchsorted(self.vout, vout) - 1, 0, len(self.vout) - 2)
        a = (vin - self.vin[i]) / (self.vin[i + 1] - self.vin[i])
        b = (vout - self.vout[j]) / (self.vout[j + 1] - self.vout[j])
        t = self.current
        return (1 - a) * ((1 - b) * t[i, j] + b * t[i, j + 1]) + a * ((1 - b) * t[i + 1, j] + b * t[i + 1, j + 1])


def response(stage, times, vin, load, start, rises, own=None):
    """The outputs for inputs vin[time, copy]. rises: whether the output goes up first, by copy."""
    miller = numpy.where(rises, stage.miller[1], stage.miller[0])
    total = load + miller + (numpy.where(rises, stage.own[1], stage.own[0]) if own is None else own)
    vout = numpy.empty_like(vin)
    vout[0] = start
    for k in range(1, len(times)):
        h = times[k] - times[k - 1]
        pushed = miller * (vin[k] - vin[k - 1]) / h
        slope = (stage.into(vin[k - 1], vout[k - 1]) + pushed) / total
        ahead = vout[k - 1] + h * slope
        vout[k] = vout[k - 1] + h / 2 * (slope + (stage.into(vin[k], ahead) + pushed) / total)
    return vout


def crossing(times, v, level, last=True):
    """When v passes the level, the last time or the first."""
    side = v >= level
    at = numpy.flatnonzero(side[1:] != side[:-1])
    if not len(at):
        return math.nan
    k = at[-1 if last else 0]
    return times[k] + (times[k + 1] - times[k]) * (level - v[k]) / (v[k + 1] - v[k])


def fit(stage, supply):
    """Finds the output's own capacitance, by edge, from the library's output waveforms."""
    worst = 0
    for rises in (0, 1):
        waves = stage.waves[rises]
        tries = numpy.linspace(0, 0.05, 501) if max(w[1][0] for w in waves) < 0.1 else numpy.linspace(0, 0.4, 801)
        errors = numpy.zeros(len(tries))
        for (slew,), (load,), at, volts in waves:
            whole = slew  # here it is the whole ramp's time, unlike in the timing tables
            times = numpy.arange(0, at[-1] * 1.5, min(whole / 40, 0.0004 * max(1, at[-1] / 0.1)))
            ramp = numpy.clip(times / whole, 0, 1) * supply
            vin = numpy.repeat((supply - ramp if rises else ramp)[:, None], len(tries), axis=1)
            out = response(stage, times, vin, load, 0.0 if rises else supply, numpy.full(len(tries), bool(rises)), own=tries)
            for c in range(len(tries)):
                errors[c] += sum(min(abs(crossing(times, out[:, c], v) - t), 1) / (at[-1] - at[0]) if not math.isnan(crossing(times, out[:, c], v)) else 1 for t, v in zip(at, volts)) / len(at) / len(waves)
        stage.own[rises] = tries[errors.argmin()]
        worst = max(worst, errors.min())
    return worst


class Cell:
    def __init__(self, text, name, supply):
        pin, others, out, inverts = CELLS[name]
        self.inverts = inverts
        pins = dict(groups(text, "pin"))
        self.capacitance = float(re.search(r"^\s*capacitance : ([\d.eE+-]+)", pins[pin], re.M)[1])
        sense = "negative_unate" if inverts else "positive_unate"
        for _, timing in groups(pins[out], "timing"):
            if f'related_pin : "{pin}"' in timing and sense in timing and "ccsn_first_stage" in timing:
                self.stages = [Stage(inside) for kind in ("first", "last") for _, inside in groups(timing, f"ccsn_{kind}_stage")]
                break
        self.misfit = max(fit(stage, supply) for stage in self.stages)

    def response(self, times, vin, load, level, supply):
        """level: the input's before, by copy. The inputs go to the other one."""
        for i, stage in enumerate(self.stages):
            last = i == len(self.stages) - 1
            vin = response(stage, times, vin, load if last else stage.waves[0][0][1][0], numpy.where(level, 0.0, supply), level.astype(bool))
            level = 1 - level
        return vin


# --- SPICE ---


def ports(pdk, cell):
    text = (pdk / "sky130-extracted" / "cells.spice").read_text()
    return re.search(rf"^\.subckt sky130_fd_sc_hd__{cell} (.*)$", text, re.M | re.I)[1].split()


def triangle(level, height, width, supply):
    """Points of a glitch whose width at half the height is given."""
    return [(0, level * supply), (0.1 * width, level * supply), (1.1 * width, (level + (-height if level else height)) * supply), (2.1 * width, level * supply)]


def transition(level, slew, tail, supply):
    """Points of a transition with this time from 20 to 80 %: a ramp, or one to the middle and an exponential tail."""
    other = 1 - level
    v = lambda part: (level + (other - level) * part) * supply
    begin = 0.1 * slew
    if not tail:
        return [(0, v(0)), (begin, v(0)), (begin + slew / 0.6, v(1))]
    # The tail has twice the time constant that would go on with the ramp's slope.
    whole = slew / (0.3 + math.log(2.5))
    middle = begin + whole / 2
    left = [0.45, 0.4, 0.35, 0.3, 0.25, 0.2, 0.15, 0.1, 0.07, 0.04, 0.02, 0.01, 0.003]
    return [(0, v(0)), (begin, v(0)), (middle, v(0.5))] + [(middle + whole * math.log(0.5 / x), v(1 - x)) for x in left] + [(middle + whole * 6, v(1))]


def inputs(corner, cell, what, level):
    """The inputs of a circuit: their points and what they are."""
    supply, slower = CORNERS[corner][2:4]
    if what in ("glitches", "chain"):
        return [((height, width), triangle(level, height, width * slower, supply)) for width in WIDTHS for height in HEIGHTS]
    if what == "transitions":
        return [((slew, tail), transition(level, slew * slower, tail, supply)) for slew in SLEWS for tail in (0, 1)]
    raise ValueError(what)


def spice(pdk, corner, title, cells, points, loads):
    """Outputs of a chain of cells for each input: the times and the voltages of every net, one table for each width."""
    section, temperature, supply, slower = CORNERS[corner][:4]
    end = max(p[-1][0] for p in points) + 0.5 * slower * (1 + max(loads) / 10)
    lines = [f"* {title}", f".lib '{pdk}/sky130-extracted/models.spice' {section}", f".include '{pdk}/sky130-extracted/cells.spice'", f".temp {temperature}", f"Vdd VPWR 0 {supply}"]
    outs = []
    for i, p in enumerate(points):
        lines.append(f"V{i} n{i}_0 0 PWL({' '.join(f'{t:.6f}n {v:.5f}' for t, v in p)})")
        for at, cell in enumerate(cells):
            pin, others, out, _ = CELLS[cell]
            nets = {"VPWR": "VPWR", "VPB": "VPWR", "VGND": "0", "VNB": "0", pin: f"n{i}_{at}", out: f"n{i}_{at + 1}", **{o: "VPWR" if x else "0" for o, x in others.items()}}
            lines += [f"X{i}_{at} {' '.join(nets[q] for q in ports(pdk, cell))} sky130_fd_sc_hd__{cell}", f"C{i}_{at} n{i}_{at + 1} 0 {loads[i] if at == len(cells) - 1 else WIRE}f"]
        outs.append(f"v(n{i}_{len(cells)})")
    lines += [f".tran {0.002 * slower}n {end}n", ".save " + " ".join(outs), ".control", "run", "set wr_singlescale", "wrdata out.txt " + " ".join(outs), ".endc", ".end\n"]
    with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR")) as own:
        (pathlib.Path(own) / "deck.sp").write_text("\n".join(lines))
        done = subprocess.run(["ngspice", "-b", "deck.sp"], cwd=own, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env={**os.environ, "OMP_NUM_THREADS": "1"})
        table = numpy.loadtxt(pathlib.Path(own) / "out.txt") if (pathlib.Path(own) / "out.txt").exists() else numpy.zeros((1, 1))
    if table[-1, 0] * 1e9 < 0.999 * end:
        raise SystemExit(f"{title}: ngspice stopped at {table[-1, 0] * 1e9} of {end} ns\n{done.stdout[-3000:]}")
    return table[:, 0] * 1e9, table[:, 1:]


def bump(times, v, before):
    """How far v goes from where it was, and for how long it is beyond half of that."""
    away = numpy.abs(v - before)
    height = away.max()
    if height < 1e-6:
        return 0.0, 0.0
    return float(height), float(crossing(times, away, height / 2) - crossing(times, away, height / 2, last=False))


def shape(what, times, v, before, supply):
    if what == "transitions":
        return [float(crossing(times, v, p * supply)) for p in PLACES]
    return bump(times, v, before)


# --- The study ---


def library(pdk, corner):
    name = CORNERS[corner][4]
    text = (pdk / f"sky130/sky130A/libs.ref/sky130_fd_sc_hd/lib/sky130_fd_sc_hd__{name}_ccsnoise.lib").read_text()
    return lambda cell: group(text, text.index(f'cell ("sky130_fd_sc_hd__{cell}")'))


def cases():
    for corner in CORNERS:
        for level in (0, 1):
            for cell in CELLS:
                for load in LOADS:
                    yield corner, "glitches", cell, level, load
                    yield corner, "transitions", cell, level, load
                yield corner, "tables", cell, level, 0
            for chain in CHAINS:
                yield corner, "chain", chain, level, LOADS[1]


def table_points(cell, level, supply):
    """The glitches of a cell's propagated_noise tables on an input at the level, and what comes out. Only cells of one stage have them for the whole cell."""
    stages = cell.stages
    if len(stages) > 1:
        return []
    out_level = 1 - level
    found = []
    for height, width, load, at, volts in stages[0].noise[out_level]:
        before = out_level * supply
        # The library's width is that of the triangle's foot. The first and last points of the output are at half of its height.
        found.append((height / supply, width / 2, load * 1e3, (abs(volts[2] - before), at[4] - at[0])))
    return found


def simulate(args, case, known_cells):
    corner, what, name, level, load = case
    supply = CORNERS[corner][2]
    if what == "tables":
        wanted = table_points(known_cells[corner, name], level, supply)
        if not wanted:
            return {"case": case, "found": []}
        points, loads, cells = [triangle(level, h, w, supply) for h, w, _, _ in wanted], [l for _, _, l, _ in wanted], [name]
    else:
        points = [p for _, p in inputs(corner, name, what, level)]
        loads, cells = [load] * len(points), CHAINS.get(name, [name])
    inverted = sum(CELLS[c][3] for c in cells) % 2
    before = (level ^ inverted) * supply
    # Glitches of very different widths in one circuit would all get the narrowest one's steps.
    found = []
    for first in range(0, len(points), len(HEIGHTS)):
        part = slice(first, first + len(HEIGHTS))
        times, v = spice(args.pdk, corner, " ".join(map(str, case)), cells, points[part], loads[part])
        found += [shape(what, times, v[:, i], before, supply) for i in range(v.shape[1])]
    return {"case": case, "found": found}


def model(args, cells, case):
    """The same by the model; for chains also with triangles handed on."""
    corner, what, name, level, load = case
    supply, slower = CORNERS[corner][2:4]
    if what == "tables":
        points = [(triangle(level, h, w, supply), l) for h, w, l, _ in table_points(cells[corner, name], level, supply)]
    else:
        points = [(p, load) for _, p in inputs(corner, name, what, level)]
    names = CHAINS.get(name, [name])
    found, simple = [], []
    for first in range(0, len(points), len(HEIGHTS)):
        part = points[first:first + len(HEIGHTS)]
        end = max(p[-1][0] for p, _ in part) + 0.5 * slower * (1 + max(l for _, l in part) / 10)
        times = numpy.arange(0, end, 0.0005 * slower)
        started = numpy.stack([numpy.interp(times, [t for t, _ in p], [v for _, v in p]) for p, _ in part], axis=1)
        for into, by_shape in ((found, False), (simple, True)):
            if by_shape and len(names) == 1:
                continue
            vin, at = started, level
            for i, cell in enumerate(names):
                here = cells[corner, cell]
                to = numpy.array([l for _, l in part]) * 1e-3 if i == len(names) - 1 else WIRE * 1e-3 + cells[corner, names[i + 1]].capacitance
                vin = here.response(times, vin, to, numpy.full(len(part), at), supply)
                at ^= here.inverts
                if by_shape and i < len(names) - 1:
                    heights = [bump(times, vin[:, c], at * supply) for c in range(len(part))]
                    triangles = [triangle(at, h / supply, max(w, 0.001), supply) for h, w in heights]
                    vin = numpy.stack([numpy.interp(times, [t for t, _ in p], [v for _, v in p]) for p in triangles], axis=1)
            into += [shape(what, times, vin[:, c], at * supply, supply) for c in range(len(part))]
    return found, simple


def read_cells(args):
    used = set(CELLS)
    of = {corner: library(args.pdk, corner) for corner in CORNERS}
    return {(corner, name): Cell(of[corner](name), name, CORNERS[corner][2]) for corner in CORNERS for name in used}


def run(args):
    results = args.work / "results.json"
    known = {tuple(r["case"]): r for r in json.loads(results.read_text())} if results.exists() else {}
    left = [case for case in cases() if case not in known]
    cells = read_cells(args)
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for at, result in enumerate(pool.map(lambda case: simulate(args, case, cells), left), 1):
            known[tuple(result["case"])] = result
            if at % 20 == 0 or at == len(left):
                results.write_text(json.dumps(list(known.values())))
                print(f"{at} of {len(left)}", flush=True)


def least(outputs, limit):
    """The least of HEIGHTS, or between two of them, whose output gets as high as the limit."""
    for i, out in enumerate(outputs):
        if out >= limit:
            return HEIGHTS[i] if i == 0 else HEIGHTS[i - 1] + (HEIGHTS[i] - HEIGHTS[i - 1]) * (limit - outputs[i - 1]) / (out - outputs[i - 1])
    return None


def summary(values):
    ordered = sorted(map(abs, values))
    return f"mean {statistics.fmean(values):7.3f}, 95 % within {ordered[int(0.95 * (len(ordered) - 1))]:6.3f}, worst {max(values, key=abs):7.3f}"


def report(args):
    known = {tuple(r["case"]): r["found"] for r in json.loads((args.work / "results.json").read_text())}
    cells = read_cells(args)
    for corner in CORNERS:
        supply = CORNERS[corner][2]
        print(f"\n{corner}")
        print("  the outputs' own capacitance (fF, falling and rising, by stage), and how far off the library's waveforms are, in % of the time from their first point to their last")
        for name in CELLS:
            cell = cells[corner, name]
            print(f"    {name:9}" + "   ".join(f"{1e3 * s.own[0]:5.1f} {1e3 * s.own[1]:5.1f}" for s in cell.stages) + f"   {100 * cell.misfit:.1f}")
        print("  glitches: the output's height by the model less SPICE's, in parts of the supply")
        every, false, missed, passed, needed = [], 0, 0, 0, []
        for name in CELLS:
            errors = []
            for level in (0, 1):
                for load in LOADS:
                    case = corner, "glitches", name, level, load
                    found = model(args, cells, case)[0]
                    for first in range(0, len(found), len(HEIGHTS)):
                        both = [least([f[0] for f in of[first:first + len(HEIGHTS)]], 0.3 * supply) for of in (found, known[case])]
                        if None not in both and HEIGHTS[0] not in both:
                            needed.append(both[0] - both[1])
                    for (h, _), (g, _) in zip(found, known[case]):
                        errors.append((h - g) / supply)
                        passed += g >= 0.3 * supply
                        missed += g >= 0.3 * supply > h
                        false += h >= 0.3 * supply > g
            every += errors
            print(f"    {name:9} {summary(errors)}")
        print(f"    all       {summary(every)}; of {len(every)}, {passed} pass on 0.3 of the supply: {missed} of them missed, {false} others found")
        print(f"  the least input height that passes on 0.3 of the supply, by the model less SPICE's ({len(needed)} cells, widths and loads): {summary(needed)}")
        for what, which in (("model against SPICE", 0), ("tables against SPICE", 1), ("model against tables", 2)):
            errors, widths = [], []
            for name in CELLS:
                for level in (0, 1):
                    case = corner, "tables", name, level, 0
                    wanted = [t[3] for t in table_points(cells[corner, name], level, supply)]
                    if not wanted:
                        continue
                    for a, b in zip(wanted if which == 1 else model(args, cells, case)[0], wanted if which == 2 else known[case]):
                        errors.append((a[0] - b[0]) / supply)
                        widths.append(a[1] / b[1] - 1)
            print(f"  the tables' glitches, {what}: height {summary(errors)}; width {summary(widths)}")
        for chain in CHAINS:
            waves, triangles = [], []
            for level in (0, 1):
                case = corner, "chain", chain, level, LOADS[1]
                a, b = model(args, cells, case)
                waves += [(x[0] - y[0]) / supply for x, y in zip(a, known[case])]
                triangles += [(x[0] - y[0]) / supply for x, y in zip(b, known[case])]
            print(f"  through {chain}: waveforms {summary(waves)}\n  {'':{8 + len(chain)}}  triangles {summary(triangles)}")
        delays, tails, slews = [], [], []
        for name in CELLS:
            for level in (0, 1):
                for load in LOADS:
                    case = corner, "transitions", name, level, load
                    a, b = model(args, cells, case)[0], known[case]
                    for i, slew in enumerate(SLEWS):
                        middle = [next(t for t, v in p if abs(v - supply / 2) < 1e-6) if tail else p[1][0] + slew * CORNERS[corner][3] / 1.2 for (_, tail), p in inputs(corner, name, "transitions", level)[2 * i:2 * i + 2]]
                        delay = [[row[2 * i + tail][1] - middle[tail] for tail in (0, 1)] for row in (a, b)]
                        whole = slew * CORNERS[corner][3] + abs(delay[1][0])
                        delays.append(100 * (delay[0][0] - delay[1][0]) / whole)
                        tails.append((100 * (delay[1][0] - delay[1][1]) / whole, 100 * (delay[0][1] - delay[1][1]) / whole))
                        took = lambda x: abs(x[2] - x[0])
                        slews.append(100 * (took(a[2 * i + 1]) / took(b[2 * i + 1]) - 1))
        print(f"  transitions: errors of the delay in % of the input's 20 to 80 % time plus the delay\n    a ramp, by the model            {summary(delays)}\n    one with a tail, as a ramp     {summary([t[0] for t in tails])}"
              f"\n    one with a tail, by the model  {summary([t[1] for t in tails])}\n    and its output's transition    {summary(slews)}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("steps", nargs="+", choices=["run", "report"])
    parser.add_argument("--work", type=pathlib.Path, default=pathlib.Path("build_glitch_propagation"))
    parser.add_argument("--jobs", type=int, default=os.cpu_count())
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    args.pdk = pathlib.Path(os.environ["STA_PDK_DIR"]).resolve()
    for step in args.steps:
        {"run": run, "report": report}[step](args)


if __name__ == "__main__":
    main()
