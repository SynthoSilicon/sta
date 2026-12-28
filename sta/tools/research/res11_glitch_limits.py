#!/usr/bin/env python3
"""RES-11: how high may a glitch be at a receiver whose library says nothing of noise?

Puts bumps of several heights and widths on an input of SKY130 cells and looks at what comes out of
them. A bump is a triangle; its width is that at half its height, as STA reports it. For
each width the report has the least height, in parts of the supply, at which

  noticed   the output moves by a tenth of the supply
  passed on it moves by 0.3 of it, what STA's glitch_min_height reports by default
  switched  it moves by half: the next cell sees a transition
  changed   for flops and latches: what is stored is another value afterwards

Each deck has one cell, input, level and width, with a copy of the cell for every height.

  run      simulates the decks with ngspice, --jobs at once; keeps the results in --work
  report   prints the least heights

Needs what tools/fetch_pdk.sh sky130 sky130-extracted puts into STA_PDK_DIR, and ngspice.
"""

import argparse
import concurrent.futures
import json
import os
import pathlib
import re
import subprocess
import tempfile

# Name: the section of the models, the temperature, the supply, how much slower than typical.
CORNERS = {"typical": ("tt", 25, 1.80, 1), "fast": ("ff", 100, 1.95, 1), "slow": ("ss", -40, 1.28, 12)}
# The input, its level, the other inputs' levels, the output.
GATES = [("inv_1", "A", level, {}, "Y") for level in (0, 1)]
GATES += [("inv_8", "A", level, {}, "Y") for level in (0, 1)]
GATES += [("buf_1", "A", level, {}, "X") for level in (0, 1)]
GATES += [("clkbuf_1", "A", level, {}, "X") for level in (0, 1)]
GATES += [("nand2_1", "A", level, {"B": 1}, "Y") for level in (0, 1)]
GATES += [("nand4_1", "A", level, {"B": 1, "C": 1, "D": 1}, "Y") for level in (0, 1)]
GATES += [("nor2_1", "A", level, {"B": 0}, "Y") for level in (0, 1)]
GATES += [("nor4_1", "A", level, {"B": 0, "C": 0, "D": 0}, "Y") for level in (0, 1)]
GATES += [("xor2_1", "A", level, {"B": b}, "X") for level in (0, 1) for b in (0, 1)]
GATES += [("mux2_1", "A0", level, {"A1": 0, "S": 0}, "X") for level in (0, 1)]
# The cell, the input with the bump, its level, the output, the clock, and what D is: stored first, then waiting.
STORAGE = [("dfxtp_1", "CLK", level, "Q", "CLK", d) for level in (0, 1) for d in ((0, 1), (1, 0))]
STORAGE += [("dfrtp_1", "RESET_B", 1, "Q", "CLK", (1, 1)), ("dlxtp_1", "GATE", 0, "Q", "GATE", (0, 1)), ("dlxtp_1", "GATE", 0, "Q", "GATE", (1, 0))]
WIDTHS = [0.02, 0.05, 0.1, 0.2, 0.5, 2]  # ns, typical
HEIGHTS = [0.025 * i for i in range(6, 41)]
LOAD = 5  # fF


def ports(pdk, cell):
    text = (pdk / "sky130-extracted" / "cells.spice").read_text()
    return re.search(rf"^\.subckt sky130_fd_sc_hd__{cell} (.*)$", text, re.M | re.I)[1].split()


def cases():
    for corner in CORNERS:
        for of in ("gate", "storage"):
            for which in range(len(GATES if of == "gate" else STORAGE)):
                for width in WIDTHS:
                    yield corner, of, which, width


def deck(pdk, corner, of, which, width):
    section, temperature, supply, slower = CORNERS[corner]
    storage = of == "storage"
    if storage:
        cell, pin, level, out, clock, (stored, waiting) = STORAGE[which]
        others = {}
    else:
        cell, pin, level, others, out = GATES[which]
    width *= slower
    ns = slower * 1.0
    # A flop or latch is first given its value by a pulse of its clock.
    start = 2.6 * ns if storage else 0.2 * ns
    middle, stop = start + width, start + 2 * width + (1.5 if storage else 1) * ns
    lines = [f"* {corner} {cell} {pin} at {level}, {width} ns", f".lib '{pdk}/sky130-extracted/models.spice' {section}", f".include '{pdk}/sky130-extracted/cells.spice'",
             f".temp {temperature}", f"Vdd VPWR 0 {supply}"]
    v = lambda x: f"{x * supply:.5f}"
    waits = {}
    if storage:
        edge = lambda a, b, at: f"{at:.5f}n {v(a)} {at + 0.1 * ns:.5f}n {v(b)}"
        lines.append(f"VD d 0 PWL(0 {v(stored)} {edge(stored, waiting, 1.7 * ns)})")
        waits["D"] = "d"
        # A flop keeps the value from the rising edge; its clock then stays at the level the bump is on.
        pulse = [f"0 {v(0)}", edge(0, 1, 0.5 * ns)] + ([edge(1, 0, 1.2 * ns)] if pin != clock or level == 0 else [])
        if pin != clock:
            lines.append(f"VC c 0 PWL({' '.join(pulse)})")
            waits[clock] = "c"
    measures = []
    for i, height in enumerate(HEIGHTS):
        nets = {"VPWR": "VPWR", "VPB": "VPWR", "VGND": "0", "VNB": "0", pin: f"i{i}", out: f"y{i}", **waits}
        nets |= {other: "VPWR" if at else "0" for other, at in others.items()}
        top = level + (height if level == 0 else -height)
        before = " ".join(pulse) if storage and pin == clock else f"0 {v(level)}"
        lines.append(f"Vi{i} i{i} 0 PWL({before} {start:.5f}n {v(level)} {middle:.5f}n {v(top)} {start + 2 * width:.5f}n {v(level)})")
        lines += [f"X{i} {' '.join(nets[p] for p in ports(pdk, cell))} sky130_fd_sc_hd__{cell}", f"C{i} y{i} 0 {LOAD}f"]
        measures += [f".meas tran b_{i} FIND v(y{i}) AT={start:.5f}n", f".meas tran h_{i} MAX v(y{i}) FROM={start:.5f}n TO={stop:.5f}n",
                     f".meas tran l_{i} MIN v(y{i}) FROM={start:.5f}n TO={stop:.5f}n", f".meas tran e_{i} FIND v(y{i}) AT={0.999 * stop:.5f}n"]
    step = min(width / 10, 0.02 * ns)
    lines += measures + [f".tran {step:.5f}n {stop:.5f}n", ".save " + " ".join(f"v(y{i})" for i in range(len(HEIGHTS))), ".end\n"]
    return "\n".join(lines)


def simulate(pdk, case):
    """By height: how far the output went from where it was, and where it ended, in parts of the supply."""
    supply = CORNERS[case[0]][2]
    with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR")) as own:
        (pathlib.Path(own) / "deck.sp").write_text(deck(pdk, *case))
        done = subprocess.run(["ngspice", "-b", "deck.sp"], cwd=own, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env={**os.environ, "OMP_NUM_THREADS": "1"})
    found = {name: float(value) / supply for name, value in re.findall(r"^([bhle]_\d+)\s*=\s*(\S+)", done.stdout, re.M)}
    if len(found) != 4 * len(HEIGHTS):
        raise SystemExit(f"{case}: only {len(found)} values\n{done.stdout[-3000:]}")
    moved = [max(found[f"h_{i}"] - found[f"b_{i}"], found[f"b_{i}"] - found[f"l_{i}"]) for i in range(len(HEIGHTS))]
    ended = [abs(found[f"e_{i}"] - found[f"b_{i}"]) for i in range(len(HEIGHTS))]
    return {"case": case, "before": found["b_0"], "moved": moved, "ended": ended}


def run(args):
    results = args.work / "results.json"
    known = {tuple(r["case"]): r for r in json.loads(results.read_text())} if results.exists() else {}
    left = [case for case in cases() if case not in known]
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for at, result in enumerate(pool.map(lambda case: simulate(args.pdk, case), left), 1):
            known[tuple(result["case"])] = result
            if at % 40 == 0 or at == len(left):
                results.write_text(json.dumps(list(known.values())))
                print(f"{at} of {len(left)}", flush=True)


def least(values, limit):
    """The least height whose value reaches the limit, between the heights that were tried; None: none does."""
    for i, value in enumerate(values):
        if value >= limit:
            if i == 0:
                return HEIGHTS[0]
            before = values[i - 1]
            return HEIGHTS[i - 1] + (HEIGHTS[i] - HEIGHTS[i - 1]) * (limit - before) / (value - before)
    return None


def report(args):
    known = {tuple(r["case"]): r for r in json.loads((args.work / "results.json").read_text())}
    show = lambda x: "    - " if x is None else f"{x:6.2f}"
    for corner in CORNERS:
        print(f"\n{corner}: the least height of a glitch, in parts of the supply; '-': none up to the whole supply")
        slower = CORNERS[corner][3]
        worst = {}
        print(f"  {'width in ns':24}" + "".join(f"{slower * width:6.2f}" for width in WIDTHS))
        for of, all_of in (("gate", GATES), ("storage", STORAGE)):
            for which, what in enumerate(all_of):
                limits = {"noticed": 0.1, "passed on": 0.3, "switched": 0.5} if of == "gate" else {"changed": 0.5}
                for name, limit in limits.items():
                    row = [least(known[corner, of, which, width]["moved" if of == "gate" else "ended"], limit) for width in WIDTHS]
                    for width, x in zip(WIDTHS, row):
                        if x is not None:
                            worst[name, width] = min(worst.get((name, width), 9), x)
                    if name in ("passed on", "changed"):
                        title = f"{what[0]} {what[1]} at {what[2]}" + (f" B={what[3]['B']}" if what[0].startswith("xor") else f" {what[5][0]} to {what[5][1]}" if of == "storage" else "")
                        print(f"  {title:24}" + "".join(map(show, row)) + f"  {name}")
        for name in ("noticed", "passed on", "switched", "changed"):
            print(f"  {'worst, ' + name:24}" + "".join(show(worst.get((name, width))) for width in WIDTHS))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("steps", nargs="+", choices=["run", "report"])
    parser.add_argument("--work", type=pathlib.Path, default=pathlib.Path("build_glitch_limits"))
    parser.add_argument("--jobs", type=int, default=os.cpu_count())
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    args.pdk = pathlib.Path(os.environ["STA_PDK_DIR"]).resolve() if "run" in args.steps else None
    for step in args.steps:
        {"run": run, "report": report}[step](args)


if __name__ == "__main__":
    main()
