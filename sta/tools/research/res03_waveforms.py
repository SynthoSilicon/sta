#!/usr/bin/env python3
"""RES-03: what does STA lose by handing the next stage a ramp instead of the real waveform?

A driver, a wire and a receiving SKY130 cell are simulated together. Then the receiver alone, with an input
that passes half of the supply at the same time but is something simpler, and the two delays through the
receiver (half to half) and its output transitions (20 to 80 %) are compared:

  ramp 20-80   a ramp with the real one's transition time from 20 to 80 %, what STA's tables take
  ramp 10-90, 30-70, 40-60   the same between other levels
  ramp first   with the transition time from 20 to 50 %, doubled in proportion: how it comes up to the middle
  ramp last    from 50 to 80 %: how it goes on after it
  library      the shape libraries are often characterised with: a ramp to the middle, then an exponential tail, at the 20 to 80 % time
  points       straight lines between the times it passes 11 levels, which a delay calculation could carry
  real         the waveform itself, as a check of the method

  run      simulates the circuits with ngspice, --jobs at once; keeps the results in --work
  report   prints the errors

Needs what tools/fetch_pdk.sh sky130 sky130-extracted puts into STA_PDK_DIR, and ngspice.
"""

import argparse
import concurrent.futures
import itertools
import json
import math
import os
import pathlib
import re
import statistics
import subprocess
import tempfile

# Name: the section of the models, the temperature, the supply, how much slower than typical.
CORNERS = {"typical": ("tt", 25, 1.80, 1), "fast": ("ff", 100, 1.95, 1), "slow": ("ss", -40, 1.28, 12)}
DRIVERS = ["inv_1", "inv_8", "nor2_1"]
# Of the whole wire, in 10 parts: ohms at the typical corner's speed, and fF.
WIRES = [(0, 5), (0, 40), (1000, 40), (4000, 40), (4000, 120), (15000, 40)]
RECEIVERS = [("inv_1", 2), ("inv_1", 20), ("inv_8", 40), ("nand2_1", 5), ("nor2_1", 5), ("buf_1", 5), ("buf_1", 30)]  # with their loads, in fF
CELLS = {"inv_1": ({}, "Y", True), "inv_8": ({}, "Y", True), "nand2_1": ({"B": 1}, "Y", True), "nor2_1": ({"B": 0}, "Y", True), "buf_1": ({}, "X", False)}
LEVELS = [0.02, 0.05, 0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9, 0.95, 0.98]
POINTS = [0.05, 0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9, 0.95]
WAYS = ["ramp 20-80", "ramp 10-90", "ramp 30-70", "ramp 40-60", "ramp first", "ramp last", "library", "points", "real"]


def ports(pdk, cell):
    text = (pdk / "sky130-extracted" / "cells.spice").read_text()
    return re.search(rf"^\.subckt sky130_fd_sc_hd__{cell} (.*)$", text, re.M | re.I)[1].split()


def head(pdk, corner, title):
    section, temperature, supply, _ = CORNERS[corner]
    return [f"* {title}", f".lib '{pdk}/sky130-extracted/models.spice' {section}", f".include '{pdk}/sky130-extracted/cells.spice'", f".temp {temperature}", f"Vdd VPWR 0 {supply}"]


def cell(pdk, name, kind, at, to):
    others, out, _ = CELLS[kind]
    nets = {"VPWR": "VPWR", "VPB": "VPWR", "VGND": "0", "VNB": "0", "A": at, out: to, **{pin: "VPWR" if level else "0" for pin, level in others.items()}}
    return f"X{name} {' '.join(nets[p] for p in ports(pdk, kind))} sky130_fd_sc_hd__{kind}"


def crossings(name, node, supply, rises):
    """Measures the last time the node passes each level, in the direction it goes."""
    return [f".meas tran {name}_{i} WHEN v({node})={(level if rises else 1 - level) * supply:.6f} {'RISE' if rises else 'FALL'}=LAST" for i, level in enumerate(LEVELS)]


def ngspice(text, wanted, keep=None):
    # ngspice sometimes finds no step for the end of a run: then it gets another end.
    for longer in (1, 1.013, 1.037):
        moved = re.sub(r"^(\.tran \S+n )(\S+)n$", lambda m: f"{m[1]}{float(m[2]) * longer}n", text, flags=re.M)
        with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR")) as own:
            (pathlib.Path(own) / "deck.sp").write_text(moved)
            done = subprocess.run(["ngspice", "-b", "deck.sp"], cwd=own, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env={**os.environ, "OMP_NUM_THREADS": "1"})
            table = (pathlib.Path(own) / keep).read_text() if keep and (pathlib.Path(own) / keep).exists() else ""
        found = {name: float(value) * 1e9 for name, value in re.findall(r"^(\w+_\d+)\s*=\s*(\S+)", done.stdout, re.M)}
        if len(found) >= wanted:
            return found, table
    raise SystemExit(f"{text.splitlines()[0]}: {len(found)} of {wanted} values\n{done.stdout[-3000:]}")


def shapes(times, supply, rises, real):
    """The simpler inputs, as PWL points (ns, V)."""
    at = dict(zip(LEVELS, times))
    middle = at[0.5]
    volts = lambda part: (part if rises else 1 - part) * supply

    def ramp(whole):
        return [(middle - whole / 2, volts(0)), (middle + whole / 2, volts(1))]

    between = lambda low, high: (at[high] - at[low]) / (high - low)
    # Half the ramp to the middle, then a pole of the ramp's slope there.
    # Between 20 and 80 % that takes 0.3 of the ramp and ln(0.5 / 0.2) poles of half of it.
    whole = (at[0.8] - at[0.2]) / (0.3 + 0.5 * math.log(2.5))
    tail = [(middle + 0.5 * whole * math.log(0.5 / left), volts(1 - left)) for left in (0.45, 0.4, 0.35, 0.3, 0.25, 0.2, 0.15, 0.1, 0.07, 0.04, 0.02, 0.01, 0.003)]
    lines = [(at[level], volts(level)) for level in POINTS]
    first = lines[0][0] - (at[0.1] - at[0.05])
    last = lines[-1][0] + 1.5 * (at[0.95] - at[0.9])
    return {"ramp 20-80": ramp(between(0.2, 0.8)), "ramp 10-90": ramp(between(0.1, 0.9)), "ramp 30-70": ramp(between(0.3, 0.7)), "ramp 40-60": ramp(between(0.4, 0.6)),
            "ramp first": ramp(between(0.2, 0.5)), "ramp last": ramp(between(0.5, 0.8)), "library": [(middle - whole / 2, volts(0)), (middle, volts(0.5)), *tail, (tail[-1][0] + whole, volts(1))],
            "points": [(first, volts(0)), *lines, (last, volts(1))], "real": real}


def cases():
    return itertools.product(CORNERS, DRIVERS, range(len(WIRES)), (False, True))


def simulate(pdk, case):
    corner, driver, wire, rises = case  # rises: the receivers' input
    supply, slower = CORNERS[corner][2:]
    ohms, farads = WIRES[wire]
    ohms *= slower
    start, ramp = 0.3 * slower, 0.08 * slower
    stop = start + ramp + (1 + farads / 40 + WIRES[wire][0] * farads * 1e-5) * slower * (1 if driver == "inv_8" else 2)
    low, high = (supply, 0) if rises else (0, supply)
    lines = head(pdk, corner, f"{corner} {driver} wire {wire} {'rise' if rises else 'fall'}")
    step = 0.002 * slower
    measures = 0
    saved = []
    for i, (kind, load) in enumerate(RECEIVERS):
        lines += [f"Vs{i} s{i} 0 PWL(0 {low} {start}n {low} {start + ramp}n {high})", cell(pdk, f"d{i}", driver, f"s{i}", f"w{i}_0")]
        for part in range(10):
            lines += [f"R{i}_{part} w{i}_{part} w{i}_{part + 1} {max(ohms / 10, 0.01)}", f"C{i}_{part} w{i}_{part + 1} 0 {farads / 10}f"]
        lines += [cell(pdk, f"r{i}", kind, f"w{i}_10", f"y{i}"), f"Cl{i} y{i} 0 {load}f"]
        out_rises = rises != CELLS[kind][2]
        lines += crossings(f"in{i}", f"w{i}_10", supply, rises) + crossings(f"out{i}", f"y{i}", supply, out_rises)
        measures += 2 * len(LEVELS)
        saved += [f"v(w{i}_10)", f"v(y{i})"]
    lines += [f".tran {step}n {stop}n", ".save " + " ".join(saved), ".control", "run", "set wr_singlescale", "set wr_vecnames", "wrdata waves.txt " + " ".join(f"v(w{i}_10)" for i in range(len(RECEIVERS))), ".endc", ".end\n"]
    first, table = ngspice("\n".join(lines), measures, "waves.txt")
    rows = [list(map(float, line.split())) for line in table.splitlines()[1:]]

    # ngspice may find no step where points of several inputs nearly coincide, so there are few inputs in a deck.
    decks, copies = {}, []
    for i, (kind, load) in enumerate(RECEIVERS):
        real, before = [], None
        for row in rows:  # no more points than it takes
            if before is None or (abs(row[1 + i] - before) > 0.004 * supply and row[0] * 1e9 > real[-1][0] + step / 4):
                real.append((row[0] * 1e9, row[1 + i]))
                before = row[1 + i]
        for way, points in shapes([first[f"in{i}_{k}"] for k in range(len(LEVELS))], supply, rises, real).items():
            shift = 2 * slower  # a wide ramp may start before time 0
            name = f"{i}_{WAYS.index(way)}"
            points = [(t + shift, v) for t, v in points]
            # On one grid: ngspice finds no step between two sources' points that are nearly at the same time.
            text = " ".join(f"{t:.4f}n {v:.6f}" for t, v in points if t > 0)
            lines, ends = decks.setdefault((i, way == "real"), ([], [stop]))
            lines += [f"V{name} a{name} 0 PWL(0 {points[0][1]:.6f} {text})", cell(pdk, f"r{name}", kind, f"a{name}", f"y{name}"), f"Cl{name} y{name} 0 {load}f"]
            lines += crossings(f"out{name}", f"y{name}", supply, rises != CELLS[kind][2])
            copies.append((i, way, name, shift))
            ends.append(points[-1][0])
    second = {}
    for which, (lines, ends) in decks.items():
        names = [name for i, way, name, _ in copies if which == (i, way == "real")]
        lines = head(pdk, corner, f"{corner} {driver} wire {wire} again, {which}") + lines
        lines += [f".tran {step}n {max(ends) + 1.5 * slower}n", ".save " + " ".join(f"v(y{name})" for name in names), ".end\n"]
        second.update(ngspice("\n".join(lines), len(names) * len(LEVELS))[0])
    half, low, high = (LEVELS.index(level) for level in (0.5, 0.2, 0.8))
    found = []
    for i, _ in enumerate(RECEIVERS):
        middle = first[f"in{i}_{half}"]
        slew = lambda at, name: at[f"{name}_{high}"] - at[f"{name}_{low}"]
        found.append({"in": slew(first, f"in{i}"), "wave": [first[f"in{i}_{k}"] - middle for k in range(len(LEVELS))], "delay": first[f"out{i}_{half}"] - middle, "slew": slew(first, f"out{i}"),
                      "ways": {way: [second[f"out{name}_{half}"] - shift - middle, slew(second, f"out{name}")] for at, way, name, shift in copies if at == i}})
    return {"case": case, "found": found}


def run(args):
    results = args.work / "results.json"
    known = {tuple(r["case"]): r for r in json.loads(results.read_text())} if results.exists() else {}
    left = [case for case in cases() if case not in known]
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for at, result in enumerate(pool.map(lambda case: simulate(args.pdk, case), left), 1):
            known[tuple(result["case"])] = result
            if at % 12 == 0 or at == len(left):
                results.write_text(json.dumps(list(known.values())))
                print(f"{at} of {len(left)}", flush=True)


def report(args):
    results = json.loads((args.work / "results.json").read_text())
    pick = lambda values, part: (ordered := sorted(values))[min(int(part * len(ordered)), len(ordered) - 1)]
    for corner in CORNERS:
        here = [(r["case"], i, f) for r in results if r["case"][0] == corner for i, f in enumerate(r["found"])]
        print(f"\n{corner}: {len(here)} stages. Error of the receiver's delay in % of its input's transition time plus its delay, and in ps; of its output's transition time in %")
        print(f"  {'':12}   mean  spread  95 % within  worst     mean ps  worst ps     slew: mean  95 % within")
        for way in WAYS:
            errors = [100 * (f["ways"][way][0] - f["delay"]) / (f["in"] + abs(f["delay"])) for _, _, f in here]
            seconds = [1e3 * (f["ways"][way][0] - f["delay"]) for _, _, f in here]
            slews = [100 * (f["ways"][way][1] / f["slew"] - 1) for _, _, f in here]
            print(f"  {way:12} {statistics.fmean(errors):6.1f} {statistics.stdev(errors):7.1f} {pick(map(abs, errors), 0.95):12.1f} {max(errors, key=abs):6.1f} {statistics.fmean(seconds):11.1f} {max(seconds, key=abs):9.1f}"
                  f" {statistics.fmean(slews):14.1f} {pick(map(abs, slews), 0.95):12.1f}")
        print("  by wire, mean error in ps (and the receiver's mean delay), ramp 20-80 / ramp first / library / points:")
        for wire, (ohms, farads) in enumerate(WIRES):
            of = [f for case, _, f in here if case[2] == wire]
            mean = lambda way: statistics.fmean(1e3 * (f["ways"][way][0] - f["delay"]) for f in of)
            print(f"    {ohms:6} ohm {farads:4} fF  {mean('ramp 20-80'):7.1f} {mean('ramp first'):7.1f} {mean('library'):7.1f} {mean('points'):7.1f}  ({1e3 * statistics.fmean(f['delay'] for f in of):.0f}, input {1e3 * statistics.fmean(f['in'] for f in of):.0f})")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("steps", nargs="+", choices=["run", "report"])
    parser.add_argument("--work", type=pathlib.Path, default=pathlib.Path("build_waveforms"))
    parser.add_argument("--jobs", type=int, default=os.cpu_count())
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    args.pdk = pathlib.Path(os.environ["STA_PDK_DIR"]).resolve() if "run" in args.steps else None
    for step in args.steps:
        {"run": run, "report": report}[step](args)


if __name__ == "__main__":
    main()
