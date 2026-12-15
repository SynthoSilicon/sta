#!/usr/bin/env python3
"""RES-05: how accurate is interpolating timing between libraries at two voltages?

SKY130's sky130_fd_sc_hd ships the same cells characterised at several supply
voltages per process/temperature corner. For every library voltage that has a
neighbour on each side, this script predicts its tables from the neighbours and
compares the prediction with the real library:

  linear     d(V) linear in V between the two bracketing libraries (plan §5.11.4)
  log        log d(V) linear in V (positive values only, else linear)
  quadratic  Lagrange through the three nearest other libraries, at least one on
             each side

Tables are compared at the target library's index points (the bracketing tables
are looked up there with multilinear interpolation, as the engine would look up
each library before interpolating in voltage). Delays, slews and pin
capacitances are compared relatively, against max(|real|, 10 ps) for delays and
slews because delays measured at 50 % cross zero for slow input slews.
Constraints (setup, hold, ...) are compared absolutely, in ps, because they
cross zero; "constraint<=1.5ns" keeps only points whose transitions are at most
1.5 ns, leaving out the 5-10 ns corners where the libraries are noisy.

"outside" is the share of points whose real value isn't between its two
neighbours' values: there the library isn't monotonic in voltage (often
characterisation noise), and no interpolation in voltage can match it.

Data: SKY130's per-cell Liberty JSON (Apache-2.0) at a pinned commit, fetched
into $STA_PDK_DIR/sky130_fd_sc_hd_json (or --cache). Nothing is committed.

Usage: res05_voltage_interpolation.py [--cache DIR] [--json OUT]
"""

import argparse
import concurrent.futures
import json
import math
import os
import statistics
import sys
import urllib.request

REPO = "google/skywater-pdk-libs-sky130_fd_sc_hd"
COMMIT = "ac7fb61f06e6470b94e8afdf7c25268f62fbd7b1"

# A spread of cell types and drive strengths.
CELLS = [
    "inv_1", "inv_4", "inv_16", "clkinv_2", "buf_1", "buf_8", "clkbuf_1", "clkbuf_16",
    "nand2_1", "nand2_4", "nand4_1", "nor2_1", "nor4_1", "and2_1", "or4_1",
    "a21oi_1", "o21ai_1", "a2111o_1", "o2bb2a_1", "xor2_1", "xnor2_1", "mux2_1",
    "mux4_1", "maj3_1", "fa_1", "ha_1", "ebufn_1", "dlygate4sd3_1", "dfxtp_1",
    "dfrtp_1", "dfbbp_1", "dlxtp_1", "sdfxtp_1", "dlrtp_1",
]

# Corner families: same process and temperature, several voltages. File suffixes.
FAMILIES = {
    "ss_n40C": {1.28: "ss_n40C_1v28", 1.35: "ss_n40C_1v35", 1.40: "ss_n40C_1v40",
                1.44: "ss_n40C_1v44", 1.60: "ss_n40C_1v60_ccsnoise", 1.76: "ss_n40C_1v76"},
    "ff_n40C": {1.56: "ff_n40C_1v56", 1.65: "ff_n40C_1v65", 1.76: "ff_n40C_1v76",
                1.95: "ff_n40C_1v95_ccsnoise"},
}

DELAY = {"cell_rise", "cell_fall"}
SLEW = {"rise_transition", "fall_transition"}
CONSTRAINT = {"rise_constraint", "fall_constraint"}


def fetch(cache):
    os.makedirs(cache, exist_ok=True)
    jobs = []
    for cell in CELLS:
        base = cell.rsplit("_", 1)[0]
        for fam in FAMILIES.values():
            for suffix in fam.values():
                name = f"sky130_fd_sc_hd__{cell}__{suffix}.lib.json"
                path = os.path.join(cache, name)
                if not os.path.exists(path):
                    url = f"https://raw.githubusercontent.com/{REPO}/{COMMIT}/cells/{base}/{name}"
                    jobs.append((url, path))

    def get(job):
        url, path = job
        with urllib.request.urlopen(url, timeout=60) as r:
            data = r.read()
        with open(path + ".tmp", "wb") as f:
            f.write(data)
        os.replace(path + ".tmp", path)

    with concurrent.futures.ThreadPoolExecutor(16) as pool:
        list(pool.map(get, jobs))
    with open(os.path.join(cache, "SOURCE"), "w") as f:
        f.write(f"https://github.com/{REPO} at {COMMIT} (Apache-2.0)\n")


def kind_of(key):
    return key.split(",", 1)[0]


def collect(obj, path, out):
    """Every timing table and pin capacitance, keyed by a voltage-independent path."""
    if isinstance(obj, dict):
        if "values" in obj and path:
            out[path] = obj
            return
        for k, v in obj.items():
            if isinstance(v, (dict, list)):
                collect(v, path + (k,), out)
            elif k in ("capacitance", "rise_capacitance", "fall_capacitance") and isinstance(v, (int, float)):
                out[path + (k,)] = {"scalar": float(v)}
    elif isinstance(obj, list):
        for i, v in enumerate(obj):
            ident = i
            if isinstance(v, dict):
                ident = (v.get("related_pin"), v.get("timing_type"), v.get("when"), i)
            collect(v, path + (str(ident),), out)


def as_grid(t):
    idx = [t[k] for k in ("index_1", "index_2", "index_3") if k in t]
    vals = t["values"]
    return idx, vals


def flat(vals):
    if isinstance(vals, list):
        for v in vals:
            yield from flat(v)
    else:
        yield float(vals)


def lookup(t, point):
    """Multilinear lookup with linear extrapolation."""
    idx, vals = as_grid(t)
    if not idx:
        return next(flat(vals))

    def rec(v, dim):
        if dim == len(idx):
            return float(v)
        axis = idx[dim]
        x = point[dim]
        if len(axis) == 1:
            return rec(v[0], dim + 1)
        i = 0
        while i < len(axis) - 2 and x > axis[i + 1]:
            i += 1
        x0, x1 = axis[i], axis[i + 1]
        f = (x - x0) / (x1 - x0)
        a, b = rec(v[i], dim + 1), rec(v[i + 1], dim + 1)
        return a + (b - a) * f

    return rec(vals, 0)


def points(t):
    idx, vals = as_grid(t)
    if not idx:
        return [((), next(flat(vals)))]
    out = []

    def rec(v, dim, pt):
        if dim == len(idx):
            out.append((tuple(pt), float(v)))
            return
        for i, x in enumerate(idx[dim]):
            rec(v[i], dim + 1, pt + [x])

    rec(vals, 0, [])
    return out


def predict(method, vs, ds, v):
    """Predict d(v) from libraries at voltages vs (sorted) with values ds."""
    below = [i for i, x in enumerate(vs) if x < v]
    above = [i for i, x in enumerate(vs) if x > v]
    lo, hi = below[-1], above[0]
    v1, v2, d1, d2 = vs[lo], vs[hi], ds[lo], ds[hi]
    if method == "linear" or (method == "log" and (d1 <= 0 or d2 <= 0)):
        return d1 + (d2 - d1) * (v - v1) / (v2 - v1)
    if method == "log":
        return math.exp(math.log(d1) + (math.log(d2) - math.log(d1)) * (v - v1) / (v2 - v1))
    # quadratic: the bracketing pair plus the nearest other library
    others = [i for i in range(len(vs)) if i not in (lo, hi)]
    if not others:
        return None
    k = min(others, key=lambda i: abs(vs[i] - v))
    xs, ys = [v1, v2, vs[k]], [d1, d2, ds[k]]
    total = 0.0
    for i in range(3):
        term = ys[i]
        for j in range(3):
            if i != j:
                term *= (v - xs[j]) / (xs[i] - xs[j])
        total += term
    return total


def pct(xs, q):
    xs = sorted(xs)
    if not xs:
        return float("nan")
    return xs[min(len(xs) - 1, int(q * (len(xs) - 1) + 0.5))]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--cache", default=os.path.join(os.environ.get("STA_PDK_DIR", "."), "sky130_fd_sc_hd_json"))
    ap.add_argument("--json", help="write the summary here")
    args = ap.parse_args()
    fetch(args.cache)

    methods = ["linear", "log", "quadratic"]
    # errs[(family, target, method, class)] -> list of errors
    errs = {}
    gaps = {}
    for fam, volts in FAMILIES.items():
        vs = sorted(volts)
        libs = {}
        for v in vs:
            libs[v] = {}
            for cell in CELLS:
                path = os.path.join(args.cache, f"sky130_fd_sc_hd__{cell}__{volts[v]}.lib.json")
                with open(path) as f:
                    tables = {}
                    collect(json.load(f), (cell,), tables)
                libs[v].update(tables)
        for target in vs[1:-1]:
            others = [v for v in vs if v != target]
            lo = max(v for v in others if v < target)
            hi = min(v for v in others if v > target)
            gaps[(fam, target)] = (lo, hi)
            for key, t in libs[target].items():
                kind = kind_of(key[-1])
                if "power" in kind or any("power" in k for k in key):
                    continue
                if kind in DELAY:
                    cls = "delay"
                elif kind in SLEW:
                    cls = "slew"
                elif kind in CONSTRAINT:
                    cls = "constraint"
                elif "scalar" in t:
                    cls = "capacitance"
                else:
                    continue
                if not all(key in libs[v] for v in others):
                    continue
                pts = [((), t["scalar"])] if "scalar" in t else points(t)
                for pt, actual in pts:
                    ds = []
                    for v in others:
                        o = libs[v][key]
                        ds.append(o["scalar"] if "scalar" in o else lookup(o, pt))
                    classes = [cls]
                    if cls == "constraint" and all(x <= 1.5 for x in pt):
                        classes.append("constraint<=1.5ns")
                    lo_d, hi_d = ds[others.index(lo)], ds[others.index(hi)]
                    outside = 0.0 if min(lo_d, hi_d) <= actual <= max(lo_d, hi_d) else 100.0
                    for c in classes:
                        errs.setdefault((fam, target, "outside", c), []).append(outside)
                    for m in methods:
                        p = predict(m, others, ds, target)
                        if p is None:
                            continue
                        if cls == "constraint":
                            e = abs(p - actual) * 1000.0  # ns -> ps
                        elif cls == "capacitance":
                            e = abs(p - actual) / abs(actual) * 100.0  # %
                        else:
                            e = abs(p - actual) / max(abs(actual), 0.010) * 100.0  # %
                        for c in classes:
                            errs.setdefault((fam, target, m, c), []).append(e)

    summary = []
    print(f"SKY130 sky130_fd_sc_hd at {COMMIT[:12]}, {len(CELLS)} cells")
    print("errors: delay/slew/capacitance in % of the real value; constraint in ps\n")
    print(f"{'corner':8} {'target':>6} {'from':>11} {'class':18} {'n':>6} {'outside':>7}  " +
          "  ".join(f"{m+' p50/p95/max':>24}" for m in methods))
    for fam, volts in FAMILIES.items():
        vs = sorted(volts)
        for target in vs[1:-1]:
            lo, hi = gaps[(fam, target)]
            for cls in ("delay", "slew", "constraint", "constraint<=1.5ns", "capacitance"):
                row = []
                n = 0
                rec = {"corner": fam, "target_v": target, "from_v": [lo, hi], "class": cls}
                for m in methods:
                    e = errs.get((fam, target, m, cls), [])
                    n = max(n, len(e))
                    stats = (pct(e, 0.5), pct(e, 0.95), max(e) if e else float("nan"))
                    rec[m] = {"p50": stats[0], "p95": stats[1], "max": stats[2], "n": len(e)}
                    row.append("%7.2f %7.2f %8.2f" % stats)
                out = errs.get((fam, target, "outside", cls), [])
                rec["outside_pct"] = statistics.mean(out) if out else float("nan")
                summary.append(rec)
                print(f"{fam:8} {target:6.2f} {lo:5.2f}-{hi:5.2f} {cls:18} {n:6} {rec['outside_pct']:6.1f}%  " +
                      "  ".join(f"{r:>24}" for r in row))
    if args.json:
        with open(args.json, "w") as f:
            json.dump({"commit": COMMIT, "cells": CELLS, "rows": summary}, f, indent=1)


if __name__ == "__main__":
    sys.exit(main())
