#!/usr/bin/env python3
"""RES-04: how far is a gate's delay from the library's when several of its inputs switch together?

A library's arc has one input switching and the others still. STA takes a gate's output as early
as the earliest of its arcs says and as late as the latest. With SKY130 cells at each pair of
inputs, two cases differ from that:

  parallel  either input alone switches the output (a NAND's falling inputs, a NOR's rising
            ones). Both together do it sooner: STA's early arrival is too late (hold)
  series    the output waits for both (a NAND's rising inputs, a NOR's falling ones). Together
            they do it later than the last alone: STA's late arrival is too early (setup)

Each deck has one cell, case, input transition and load, with a copy of the cell for every skew
between the inputs and one for each input alone, so the reference is measured like the rest and
nothing of a library's own error is in it.

Steps, each of which keeps what it made in --work:

  run      simulates the decks with ngspice, --jobs at once
  report   prints how far the output is from what STA takes, by skew, transition, load and cell

Needs what tools/fetch_pdk.sh sky130 sky130-extracted puts into STA_PDK_DIR, and ngspice.
"""

import argparse
import concurrent.futures
import json
import os
import pathlib
import re
import statistics
import subprocess
import tempfile

# Name: the section of the models, the temperature, the supply, how much slower than typical.
CORNERS = {"typical": ("tt", 25, 1.80, 1), "fast": ("ff", -40, 1.95, 1), "slow": ("ss", -40, 1.28, 12)}
# A cell: its inputs that take part, its other inputs' levels, its output, whether it inverts, and whether rising
# inputs are in series.
CELLS = {
    "nand2_1": ("AB", {}, "Y", True, True),
    "nand2_4": ("AB", {}, "Y", True, True),
    "nand3_1": ("ABC", {}, "Y", True, True),
    "nand4_1": ("ABCD", {}, "Y", True, True),
    "nor2_1": ("AB", {}, "Y", True, False),
    "nor2_4": ("AB", {}, "Y", True, False),
    "nor3_1": ("ABC", {}, "Y", True, False),
    "nor4_1": ("ABCD", {}, "Y", True, False),
    "and2_1": ("AB", {}, "X", False, True),
    "or2_1": ("AB", {}, "X", False, False),
    "a21oi_1": (("A1", "B1"), {"A2": 1}, "Y", True, False),
    "o21ai_1": (("A1", "B1"), {"A2": 0}, "Y", True, True),
}
SLEWS = [0.02, 0.1, 0.3]  # ns, from 20 to 80 %, typical
LOADS = [2, 8, 30]  # fF, for a cell of size 1
# Of the first input before the second, in parts of the whole ramp.
SKEWS = [-3, -2, -1.5, -1, -0.75, -0.5, -0.3, -0.2, -0.1, 0, 0.1, 0.2, 0.3, 0.5, 0.75, 1, 1.5, 2, 3]


def ports(pdk, cell):
    text = (pdk / "sky130-extracted" / "cells.spice").read_text()
    return re.search(rf"^\.subckt sky130_fd_sc_hd__{cell} (.*)$", text, re.M | re.I)[1].split()


def cases():
    for corner in CORNERS:
        for cell in CELLS:
            for kind in ("parallel", "series"):
                for slew in SLEWS:
                    for load in LOADS:
                        yield corner, cell, kind, slew, load


def deck(pdk, corner, cell, kind, slew, load):
    """The deck's text, and what each copy of the cell is: name -> each input's time (None: still)."""
    section, temperature, supply, slower = CORNERS[corner]
    inputs, others, out, inverts, series_rise = CELLS[cell]
    rising = series_rise == (kind == "series")
    ramp = slew * slower / 0.6
    late = 3 * ramp + 0.2 * slower
    # An input that stays leaves the output to the others.
    still = 1 if series_rise else 0
    copies = {f"alone_{p.lower()}": {q: late if q == p else None for q in inputs} for p in inputs}
    for i, skew in enumerate(SKEWS):
        copies[f"pair_{i}"] = {q: late - skew * ramp if n == 0 else late if n == 1 else None for n, q in enumerate(inputs)}
    if len(inputs) > 2:
        copies["all"] = {q: late for q in inputs}
    lines = [f"* {corner} {cell} {kind} {slew} ns {load} fF", f".lib '{pdk}/sky130-extracted/models.spice' {section}", f".include '{pdk}/sky130-extracted/cells.spice'",
             f".temp {temperature}", f"Vdd VPWR 0 {supply}"]
    size = int(cell[-1])
    out_rises = rising != inverts
    for name, times in copies.items():
        nets = {"VPWR": "VPWR", "VPB": "VPWR", "VGND": "0", "VNB": "0", out: f"y_{name}"}
        for pin, level in others.items():
            nets[pin] = "VPWR" if level else "0"
        for pin, time in times.items():
            if time is None:
                nets[pin] = "VPWR" if still else "0"
                continue
            nets[pin] = f"{pin}_{name}".lower()
            low, high = (0, supply) if rising else (supply, 0)
            lines.append(f"V{pin}_{name} {nets[pin]} 0 PWL(0 {low} {time - ramp / 2:.6f}n {low} {time + ramp / 2:.6f}n {high})")
        lines += [f"X{name} {' '.join(nets[p] for p in ports(pdk, cell))} sky130_fd_sc_hd__{cell}", f"C{name} y_{name} 0 {load * size}f"]
        edge = "RISE=1" if out_rises else "FALL=1"
        first, last = (0.2, 0.8) if out_rises else (0.8, 0.2)
        lines.append(f".meas tran t_{name} WHEN v(y_{name})={supply / 2} {edge}")
        lines.append(f".meas tran s_{name} TRIG v(y_{name}) VAL={first * supply} {edge} TARG v(y_{name}) VAL={last * supply} {edge}")
    lines += [f".tran {0.001 * slower}n {late + 3 * ramp + (1 + 0.1 * load) * slower}n", ".save " + " ".join(f"v(y_{name})" for name in copies), ".end\n"]
    return "\n".join(lines), copies


def simulate(pdk, case):
    text, copies = deck(pdk, *case)
    with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR")) as own:
        (pathlib.Path(own) / "deck.sp").write_text(text)
        done = subprocess.run(["ngspice", "-b", "deck.sp"], cwd=own, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env={**os.environ, "OMP_NUM_THREADS": "1"})
    found = {name: float(value) * 1e9 for name, value in re.findall(r"^([ts]_\w+)\s*=\s*(\S+)", done.stdout, re.M)}
    if missing := [name for name in copies if f"t_{name}" not in found or f"s_{name}" not in found]:
        raise SystemExit(f"{case}: nothing measured of {missing}\n{done.stdout[-3000:]}")
    return {"case": case, "copies": copies, "found": found}


def run(args):
    results = args.work / "results.json"
    known = {tuple(r["case"]): r for r in json.loads(results.read_text())} if results.exists() else {}
    left = [case for case in cases() if case not in known]
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for at, result in enumerate(pool.map(lambda case: simulate(args.pdk, case), left), 1):
            known[tuple(result["case"])] = result
            if at % 50 == 0 or at == len(left):
                results.write_text(json.dumps(list(known.values())))
                print(f"{at} of {len(left)}", flush=True)


def against(result, name):
    """How much later the output is than STA has it, and the delay it has, from the input that counts: (difference, delay, slews' ratio)."""
    kind, found = result["case"][2], result["found"]
    late = result["copies"][next(iter(result["copies"]))]
    late = next(t for t in late.values() if t is not None)
    arcs = [(time + found[f"t_alone_{p.lower()}"] - late, found[f"t_alone_{p.lower()}"] - late, found[f"s_alone_{p.lower()}"]) for p, time in result["copies"][name].items() if time is not None]
    sta, delay, slew = min(arcs) if kind == "parallel" else max(arcs)
    return found[f"t_{name}"] - sta, delay, found[f"s_{name}"] / slew


def report(args):
    results = json.loads((args.work / "results.json").read_text())
    for corner in CORNERS:
        for kind in ("parallel", "series"):
            here = [r for r in results if r["case"][0] == corner and r["case"][2] == kind]
            print(f"\n{corner}, {kind}: difference of the output's time from STA's, in % of the arc's delay; worst of any skew (all inputs together)")
            print(f"  {'':10}" + "".join(f"  {slew * CORNERS[corner][3]:4.2f} ns {load:2} fF" for slew in SLEWS for load in LOADS) + "   output slew's ratio")
            for cell in CELLS:
                row, slews = "", []
                for slew in SLEWS:
                    for load in LOADS:
                        r = next((r for r in here if r["case"][1] == cell and r["case"][3:] == [slew, load]), None)
                        if not r:
                            row += f"{'-':>15}"
                            continue
                        pairs = [against(r, name) for name in r["copies"] if name.startswith("pair")]
                        difference, delay, _ = (min if kind == "parallel" else max)(pairs)
                        slews.append(against(r, f"pair_{SKEWS.index(0)}")[2])
                        together = against(r, "all") if "all" in r["copies"] else None
                        row += f"{100 * difference / delay:7.0f}" + (f" ({100 * together[0] / together[1]:4.0f})" if together else " " * 7) + " "
                if slews:
                    print(f"  {cell:10}{row}   {min(slews):4.2f} to {max(slews):4.2f}")
            print(f"\n{corner}, {kind}: by skew in parts of the ramp, mean over cells and loads, in % of the delay")
            print("  slew   " + "".join(f"{skew:6}" for skew in SKEWS))
            for slew in SLEWS:
                of = [r for r in here if r["case"][3] == slew]
                if of:
                    print(f"  {slew * CORNERS[corner][3]:4.2f} ns" + "".join(f"{100 * statistics.fmean(against(r, f'pair_{i}')[0] / against(r, f'pair_{i}')[1] for r in of):6.0f}" for i in range(len(SKEWS))))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("steps", nargs="+", choices=["run", "report"])
    parser.add_argument("--work", type=pathlib.Path, default=pathlib.Path("build_mis"))
    parser.add_argument("--jobs", type=int, default=os.cpu_count())
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    args.pdk = pathlib.Path(os.environ["STA_PDK_DIR"]).resolve() if "run" in args.steps else None
    for step in args.steps:
        {"run": run, "report": report}[step](args)


if __name__ == "__main__":
    main()
