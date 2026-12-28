#!/usr/bin/env python3
"""RES-05: how well would STA time cells that each have a supply of their own, as the power grid's drop gives them?

Two studies with SKY130 cells:

  chain    ten gates in a row, each with its own drop of 0 to 10 % of the supply, on the supply alone or shared with a
           bounce of the ground. The time through them is compared with what STA would say from the same chain at the
           full supply and at 90 % of it, so that nothing of a library's own error is in it:

             full          every gate at the full supply
             lowest        every gate at 90 %, the lowest any may have
             average       every gate at the chain's average
             own           each gate at its own supply, its delay between those of the two chains (log interpolation)
             own, crossing the same, and where on its driver's swing each gate's input crosses its threshold
             and closer    that, with a third chain at 95 % of the supply to go between
             and driver    that, with a supply for each gate that is half its own and half what turns its transistors on:
                           the level its driver gives it against its other rail. In a gate of two stages, only the first has it

  dip      one gate whose supply dips by 10 or 20 % for a while, of several lengths and at several times. The delay is
           compared with that at a constant supply, which is the dip's average over some window, or its lowest value

  run      simulates the circuits with ngspice, --jobs at once; keeps the results in --work
  report   prints the errors

Needs what tools/fetch_pdk.sh sky130 sky130-extracted puts into STA_PDK_DIR, and ngspice.
"""

import argparse
import concurrent.futures
import json
import math
import os
import pathlib
import random
import re
import statistics
import subprocess
import tempfile

# Name: the section of the models, the temperature, the supply, how much slower than typical.
CORNERS = {"typical": ("tt", 25, 1.80, 1), "fast": ("ff", -40, 1.95, 1), "slow": ("ss", -40, 1.28, 12)}
# A cell: the input that switches, its other inputs' levels, its output, whether it inverts.
CELLS = {
    "inv_1": ("A", {}, "Y", True),
    "inv_4": ("A", {}, "Y", True),
    "buf_1": ("A", {}, "X", False),
    "buf_4": ("A", {}, "X", False),
    "nand2_1": ("A", {"B": 1}, "Y", True),
    "nand3_1": ("A", {"B": 1, "C": 1}, "Y", True),
    "nor2_1": ("A", {"B": 0}, "Y", True),
    "nor3_1": ("A", {"B": 0, "C": 0}, "Y", True),
    "and2_1": ("A", {"B": 1}, "X", False),
    "or2_1": ("A", {"B": 0}, "X", False),
    "a21oi_1": ("A1", {"A2": 1, "B1": 0}, "Y", True),
    "o21ai_1": ("A1", {"A2": 0, "B1": 1}, "Y", True),
}
STAGES = 10
DROP = 0.1
CHAINS = 24  # of each corner and kind
DROPS = 6  # ways the supplies of a chain drop
WAYS = ("full", "lowest", "average", "own", "own, crossing", "and closer", "and driver")
DIP_CELLS = ["inv_1", "nand2_1", "nor2_1", "buf_1"]
DEPTHS = [0.1, 0.2]
LENGTHS = [0.5, 1, 2, 4, 10]  # of the whole dip, in parts of the time the gate switches
PLACES = [-1, -0.5, -0.25, 0, 0.25, 0.5, 1]  # of its deepest point after the middle of that, in the same
LEVELS = [0.8, 0.85, 0.9, 0.95, 1]  # the constant supplies


def ports(pdk, cell):
    text = (pdk / "sky130-extracted" / "cells.spice").read_text()
    return re.search(rf"^\.subckt sky130_fd_sc_hd__{cell} (.*)$", text, re.M | re.I)[1].split()


def head(pdk, corner, title):
    section, temperature = CORNERS[corner][:2]
    return [f"* {title}", f".lib '{pdk}/sky130-extracted/models.spice' {section}", f".include '{pdk}/sky130-extracted/cells.spice'", f".temp {temperature}"]


def instance(pdk, name, kind, at, to, high, low):
    pin, others, out, _ = CELLS[kind]
    nets = {"VPWR": high, "VPB": high, "VGND": low, "VNB": low, pin: at, out: to, **{p: high if level else low for p, level in others.items()}}
    return f"X{name} {' '.join(nets[p] for p in ports(pdk, kind))} sky130_fd_sc_hd__{kind}"


def ngspice(text, wanted, needed=True):
    # ngspice sometimes finds no step for the end of a run: then it gets another end.
    for longer in (1, 1.01319, 1.03771) if not needed else (1, 1.01319, 1.03771, 1.07193, 1.11537, 1.16713, 1.23191, 1.30117):
        moved = re.sub(r"^(\.tran \S+n )(\S+)n$", lambda m: f"{m[1]}{float(m[2]) * longer}n", text, flags=re.M)
        with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR")) as own:
            (pathlib.Path(own) / "deck.sp").write_text(moved)
            done = subprocess.run(["ngspice", "-b", "deck.sp"], cwd=own, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env={**os.environ, "OMP_NUM_THREADS": "1"})
        found = {name: float(value) * 1e9 for name, value in re.findall(r"^(m\w+)\s*=\s*(\S+)", done.stdout, re.M) if value != "failed"}
        if not (missing := [name for name in wanted if name not in found]):
            return found
    if not needed:
        return found
    raise SystemExit(f"{text.splitlines()[0]}: nothing measured of {missing[:5]}\n{done.stdout[-3000:]}")


def cases():
    for corner in CORNERS:
        for kind in ("supply", "both"):
            for n in range(CHAINS):
                yield "chain", corner, kind, n
        for cell in DIP_CELLS:
            for load in (4, 20):
                for rises in (False, True):
                    yield "dip", corner, cell, load, rises


def chain(pdk, case):
    _, corner, kind, n = case
    supply, slower = CORNERS[corner][2:]
    luck = random.Random(f"{corner} {kind} {n}")
    kinds = [luck.choice(list(CELLS)) for _ in range(STAGES)]
    loads = [luck.uniform(1, 25) for _ in range(STAGES)]
    rises = bool(n % 2)
    ways = {"full": [(0, 0)] * STAGES, "middle": [(DROP / 2, 0)] * STAGES, "lowest": [(DROP, 0)] * STAGES}
    for i in range(DROPS):
        parts = [luck.uniform(0, DROP) for _ in range(STAGES)]
        shares = [luck.random() if kind == "both" else 1 for _ in range(STAGES)]
        ways[f"own{i}"] = [(d * s, d * (1 - s)) for d, s in zip(parts, shares)]
    ramp = 0.1 * slower
    start = 0.2 * slower
    ends = (0, supply) if rises else (supply, 0)
    lines = head(pdk, corner, f"chain {corner} {kind} {n}") + [f"Vin in 0 PWL(0 {ends[0]} {start}n {ends[0]} {start + ramp}n {ends[1]})"]
    wanted = []
    for way, drops in ways.items():
        rail = "in"
        up = rises
        for i, (cell, load, (high, low)) in enumerate(zip(kinds, loads, drops)):
            top, bottom = supply * (1 - high), supply * low
            here = f"{way}_{i}"
            lines += [f"Vp{here} p{here} 0 {top}", f"Vg{here} g{here} 0 {bottom}", instance(pdk, here, cell, rail, f"y{here}", f"p{here}", f"g{here}"), f"C{here} y{here} 0 {load}f"]
            rail = f"y{here}"
            up = up != CELLS[cell][3]
            for part in (0.2, 0.5, 0.8):
                name = f"m{here}_{round(10 * part)}"
                lines.append(f".meas tran {name} WHEN v(y{here})={bottom + part * (top - bottom)} {'RISE' if up else 'FALL'}=LAST")
                wanted.append(name)
    lines += [f".tran {0.002 * slower}n {start + (0.45 if slower == 1 else 1) * STAGES * slower}n", ".save " + " ".join(f"v(y{way}_{i})" for way in ways for i in range(STAGES)), ".end\n"]
    found = ngspice("\n".join(lines), wanted)
    edges, up = [], rises
    for cell in kinds:
        up = up != CELLS[cell][3]
        edges.append(up)
    return {"case": case, "supply": supply, "drops": ways, "edges": edges, "inverts": [CELLS[cell][3] for cell in kinds], "found": {way: [[found[f"m{way}_{i}_{k}"] for k in (2, 5, 8)] for i in range(STAGES)] for way in ways}}


def dip(pdk, case):
    _, corner, cell, load, rises = case
    supply, slower = CORNERS[corner][2:]
    ramp = 0.1 * slower
    ends = (0, supply) if rises else (supply, 0)
    out_rises = rises != CELLS[cell][3]
    start = 6 * slower

    def simulate(title, supplies, stop, needed=True):
        lines = head(pdk, corner, f"dip {corner} {cell} {load} {rises} {title}") + [f"Vin in 0 PWL(0 {ends[0]} {start - ramp / 2}n {ends[0]} {start + ramp / 2}n {ends[1]})"]
        wanted = []
        for name, source in supplies.items():
            lines += [f"Vp{name} p{name} 0 {source}", instance(pdk, name, cell, "in", f"y{name}", f"p{name}", "0"), f"C{name} y{name} 0 {load}f"]
            for part in (0.2, 0.5, 0.8) if name == f"c{len(LEVELS) - 1}" else (0.5,):
                measured = f"m{name}_{round(10 * part)}"
                lines.append(f".meas tran {measured} WHEN v(y{name})={part * supply} TD={start - 2 * ramp}n {'RISE' if out_rises else 'FALL'}=1")
                wanted.append(measured)
        lines += [f".tran {0.001 * slower}n {stop}n", ".save " + " ".join(f"v(y{name})" for name in supplies), ".end\n"]
        return ngspice("\n".join(lines), wanted, needed)

    still = simulate("constant", {f"c{i}": level * supply for i, level in enumerate(LEVELS)}, start + 15 * slower)
    delays = [still[f"mc{i}_5"] - start for i in range(len(LEVELS))]
    # From the start of its input's ramp to the end of its output's, at the full supply.
    full = len(LEVELS) - 1
    done = max(still[f"mc{full}_{k}"] for k in (2, 8)) - start
    whole = done + ramp / 2
    dips, sources = [], {}
    for depth in DEPTHS:
        for length in LENGTHS:
            for place in PLACES:
                at, wide = (done - ramp / 2) / 2 + place * whole, length * whole
                points = [(start + at - wide / 2, 1), (start + at, 1 - depth), (start + at + wide / 2, 1)]
                sources[f"d{len(dips)}"] = f"PWL(0 {supply} " + " ".join(f"{t:.4f}n {part * supply:.6f}" for t, part in points) + ")"
                dips.append({"depth": depth, "length": length, "place": place, "at": at, "wide": wide})
    moved = {}
    # ngspice may find no step where points of several supplies nearly coincide: then each has a deck.
    for i in range(0, len(dips), 7):
        names = [f"d{k}" for k in range(i, min(i + 7, len(dips)))]
        for together in (names, *([name] for name in names)):
            if not all(f"m{name}_5" in moved for name in together):
                moved.update(simulate(f"moving {i}", {name: sources[name] for name in together}, start + 8 * slower, len(together) == 1))
    for i, one in enumerate(dips):
        one["delay"] = moved[f"md{i}_5"] - start
    return {"case": case, "ramp": ramp, "done": done, "delays": delays, "dips": dips}


def run(args):
    results = args.work / "results.json"
    known = {tuple(r["case"]): r for r in json.loads(results.read_text())} if results.exists() else {}
    left = [case for case in cases() if case not in known]
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for at, result in enumerate(pool.map(lambda case: (chain if case[0] == "chain" else dip)(args.pdk, case), left), 1):
            known[tuple(result["case"])] = result
            if at % 12 == 0 or at == len(left):
                results.write_text(json.dumps(list(known.values())))
                print(f"{at} of {len(left)}", flush=True)


def between(a, b, part):
    """From a to b, by the logarithm where both are above 0."""
    return a * (b / a) ** part if a > 0 and b > 0 else a + (b - a) * part


def estimates(r, way):
    """What STA would say of each stage but the first, and what it is: name -> [ns]."""
    supply, full, lowest, own, drops = r["supply"], r["found"]["full"], r["found"]["lowest"], r["found"][way], r["drops"][way]
    middle_way = r["found"]["middle"]
    out = {name: [] for name in WAYS + ("is",)}
    mean = statistics.fmean(sum(d) for d in drops[1:]) / DROP
    slew = lambda at, i: abs(at[i][2] - at[i][0]) / 0.6
    for i in range(1, STAGES):
        fast, slow = (at[i][1] - at[i - 1][1] for at in (full, lowest))
        out["full"].append(fast)
        out["lowest"].append(slow)
        out["average"].append(between(fast, slow, mean))
        mine = between(fast, slow, sum(drops[i]) / DROP)
        out["own"].append(mine)
        # The input's ramp goes over its driver's swing; this gate's threshold is half of its own.
        (high, low), (top, bottom) = drops[i - 1], drops[i]
        middle = lambda drop: (1 - drop[0] + drop[1]) / 2
        off = (middle((top, bottom)) - middle((high, low))) / (1 - high - low)
        ramp = between(slew(full, i - 1), slew(lowest, i - 1), (high + low) / DROP)
        crossing = (off if r["edges"][i - 1] else -off) * ramp
        out["own, crossing"].append(mine + crossing)
        half = middle_way[i][1] - middle_way[i - 1][1]

        def at(drop):
            part = 2 * drop / DROP
            return between(fast, half, part) if part < 1 else between(half, slow, part - 1)

        out["and closer"].append(at(top + bottom) + crossing)
        # A rising input is as high as its driver's supply, a falling one as low as its driver's ground.
        turned_on = high + bottom if r["edges"][i - 1] else top + low
        weight = 0.5 if r["inverts"][i] else 0.25
        out["and driver"].append(at((1 - weight) * (top + bottom) + weight * turned_on) + crossing)
        out["is"].append(own[i][1] - own[i - 1][1])
    return out


def average(one, first, last):
    """The supply's average between two times after the input's middle, in parts of the full one."""
    steps = 400
    total = 0
    for k in range(steps):
        t = first + (last - first) * (k + 0.5) / steps
        total += 1 - one["depth"] * max(0, 1 - abs(t - one["at"]) / (one["wide"] / 2))
    return total / steps


def constant(r, level):
    """The delay at a constant supply."""
    level = min(max(level, LEVELS[0]), LEVELS[-1])
    i = min(int((level - LEVELS[0]) / 0.05 + 1e-9), len(LEVELS) - 2)
    return between(r["delays"][i], r["delays"][i + 1], (level - LEVELS[i]) / (LEVELS[i + 1] - LEVELS[i]))


def report(args):
    results = json.loads((args.work / "results.json").read_text())
    pick = lambda values, part: (ordered := sorted(values))[min(int(part * len(ordered)), len(ordered) - 1)]
    print("Chains: the error of the time through nine gates, in % of it (mean, 95 % within, most too short, most too long), and of one gate's delay in ps (95 % within)")
    for corner in CORNERS:
        for kind in ("supply", "both"):
            here = [estimates(r, way) for r in results if r["case"][:3] == ["chain", corner, kind] for way in r["found"] if way.startswith("own")]
            if not here:
                continue
            print(f"\n{corner}, drop on {'the supply' if kind == 'supply' else 'supply and ground'}: {len(here)} chains of {1e3 * statistics.fmean(sum(e['is']) for e in here):.0f} ps on average")
            for name in WAYS:
                errors = [100 * (sum(e[name]) / sum(e["is"]) - 1) for e in here]
                gates = [1e3 * abs(a - b) for e in here for a, b in zip(e[name], e["is"])]
                print(f"  {name:14}{statistics.fmean(errors):7.1f}{pick(map(abs, errors), 0.95):7.1f}{min(errors):7.1f}{max(errors):7.1f}{pick(gates, 0.95):9.1f}")
    windows = {
        "lowest value": lambda r, one: 1 - one["depth"],
        "input's middle to output's": lambda r, one: average(one, 0, r["delays"][-1]),
        "input's start to output's middle": lambda r, one: average(one, -r["ramp"] / 2, r["delays"][-1]),
        "input's start to output's end": lambda r, one: average(one, -r["ramp"] / 2, r["done"]),
        "input's middle to output's end": lambda r, one: average(one, 0, r["done"]),
        "ten times the switching": lambda r, one: average(one, r["done"] / 2 - 5 * (r["done"] + r["ramp"] / 2), r["done"] / 2 + 5 * (r["done"] + r["ramp"] / 2)),
        "none": lambda r, one: 1,
    }
    print("\nDips: the error of a gate's delay with a constant supply, in % of the delay (mean, 95 % within, most too short, most too long), by the dip's length in parts of the switching")
    for corner in CORNERS:
        for depth in DEPTHS:
            here = [(r, one) for r in results if r["case"][:2] == ["dip", corner] for one in r["dips"] if one["depth"] == depth]
            if not here:
                continue
            print(f"\n{corner}, {100 * depth:.0f} % deep: the delay grows by {100 * max(one['delay'] / r['delays'][-1] - 1 for r, one in here):.0f} % at most")
            for name, level in windows.items():
                errors = [(one["length"], r["case"][4] != CELLS[r["case"][2]][3], 100 * (constant(r, level(r, one)) / one["delay"] - 1)) for r, one in here]
                every = [e for _, _, e in errors]
                rising = [e for _, up, e in errors if up]
                falling = [e for _, up, e in errors if not up]
                print(f"  {name:34}{statistics.fmean(every):7.1f}{pick(map(abs, every), 0.95):7.1f}{min(every):7.1f}{max(every):7.1f}   rising {pick(map(abs, rising), 0.95):5.1f}, falling {pick(map(abs, falling), 0.95):5.1f}   "
                      + " ".join(f"{pick([abs(e) for of, _, e in errors if of == length], 0.95):6.1f}" for length in LENGTHS))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("steps", nargs="+", choices=["run", "report"])
    parser.add_argument("--work", type=pathlib.Path, default=pathlib.Path("build_supply_drop"))
    parser.add_argument("--jobs", type=int, default=os.cpu_count())
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    args.pdk = pathlib.Path(os.environ["STA_PDK_DIR"]).resolve() if "run" in args.steps else None
    for step in args.steps:
        {"run": run, "report": report}[step](args)


if __name__ == "__main__":
    main()
