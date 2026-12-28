#!/usr/bin/env python3
"""RES-09: how large are the errors in the CSV files of res09_limits.tcl?

    res09_limits.py arcs out.csv ...          a library's delays and transition times
    res09_limits.py constraints out.csv ...   its constraint times

An error is the library's value less SPICE's. For a delay it is also taken as a part of what
tests/tcl/sky130_library_test.tcl takes: SPICE's delay, or a fifth of the input's transition time if that is more.
"""

import csv
import sys


def rows(name, quantities):
    with open(name, newline="") as file:
        for row in csv.DictReader(file):
            if row["quantity"] in quantities and row["spice_value"] and row["sta_value"]:
                yield row | {key: float(row[key] or 0) for key in ("sta_value", "spice_value", "error", "input_slew", "related_slew", "load")}


def at(values, part):
    values = sorted(values)
    return values[min(len(values) - 1, int(part * len(values)))]


def arcs(names):
    print(f"{'file':44} {'':5} {'values':>6} {'mean':>6} {'|50 %|':>6} {'|95 %|':>6} {'|99 %|':>6} {'most':>6}  above 5 % and 5 ps, 10 % and 10 ps, 20 % and 20 ps")
    for name in names:
        for quantity in ("DELAY", "SLEW"):
            found = list(rows(name, {quantity}))
            if not found:
                continue
            parts = [r["error"] / max(abs(r["spice_value"]), r["input_slew"] / 5 if quantity == "DELAY" else 0) for r in found]
            size = [abs(p) for p in parts]
            over = [sum(abs(r["error"]) > t and abs(r["error"]) > p * abs(r["spice_value"]) for r in found) / len(found) for p, t in ((0.05, 0.005), (0.1, 0.01), (0.2, 0.02))]
            print(f"{name.rsplit('/', 1)[-1]:44} {quantity:5} {len(found):6} {sum(parts) / len(parts):6.1%} {at(size, .5):6.1%} {at(size, .95):6.1%} {at(size, .99):6.1%} {max(size):6.1%}  " + " ".join(f"{o:6.1%}" for o in over))


def constraints(names):
    print(f"{'file':44} {'values':>6} {'mean':>7} {'|50 %|':>7} {'|95 %|':>7} {'most':>7} {'library asks less by':>7}, ps")
    for name in names:
        errors = [1000 * r["error"] for r in rows(name, {"MARGIN"})]
        if errors:
            size = [abs(e) for e in errors]
            print(f"{name.rsplit('/', 1)[-1]:44} {len(errors):6} {sum(errors) / len(errors):7.0f} {at(size, .5):7.0f} {at(size, .95):7.0f} {max(size):7.0f} {-min(errors):7.0f}")


if __name__ == "__main__":
    {"arcs": arcs, "constraints": constraints}[sys.argv[1]](sys.argv[2:])
