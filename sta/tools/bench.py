#!/usr/bin/env python3
"""Runs STA's benchmark and records it (plan §4.8, §7.3).

    STA_BENCH_DATA=<layout_engine>/test_data/ISPD22__final_benchmarks \\
        tools/bench.py <le_shell> [--cells 1000000] [--threads 1,8] [--note text] [--out file.json]

The design is ISPD22's AES_1 (16,509 Nangate45 cells after place and route, its clock tree
included), as many times as it takes in one flat netlist, each block's outputs the next one's
inputs. Every net has RC of a routed net's size, made here from its fanout. The netlist and the
SPEF are written to --work, a directory that is emptied first.

Each number of threads is a process of its own, which runs tools/bench.tcl. The result is one
JSON file in benchmark_results: the machine, the commit, and by number of threads the seconds
of each step. Another process measures the megabytes. --against prints it beside an earlier one.
"""

import argparse
import datetime
import json
import os
import pathlib
import platform
import random
import re
import shutil
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
OUTPUTS = {"Z", "ZN", "Q", "QN", "S", "CO", "GCK"}  # Nangate45's


def cells_of(netlist):
    """The block's cells: (reference, instance, [(pin, net)]). Names have no brackets, as they are used in a flat netlist."""
    cells = []
    text = re.sub(r"/\*.*?\*/|//[^\n]*", "", netlist, flags=re.S)
    plain = lambda name: re.sub(r"\W", "_", name.strip().lstrip("\\").rstrip("]"))
    for statement in text.split(";"):
        found = re.match(r"\s*(\w+_X\d+)\s+(\\\S+\s|\w+)\s*\((.*)\)\s*$", statement, re.S)
        if found:
            pins = re.findall(r"\.(\w+)\s*\(\s*(\\\S+\s(?:\[\d+\])?|[\w\[\]]+)\s*\)", found[3])
            cells.append((found[1], plain(found[2]), [(pin, plain(net)) for pin, net in pins]))
    return cells


def generate(data, work, wanted):
    """Writes the design into `work`; returns how many cells it has."""
    cells = cells_of((data / "AES_1" / "design_original.v").read_text())
    blocks = max(1, round(wanted / len(cells)))
    shared = {"clk", "reset_n", "cs", "we"} | {f"address_{i}" for i in range(8)}
    inputs, outputs = {f"write_data_{i}": i for i in range(32)}, {f"read_data_{i}": i for i in range(32)}

    def name(block, net):
        if net in shared:
            return net
        if net in inputs:
            return net if block == 0 else f"d{block}_{inputs[net]}"
        if net in outputs:
            return net if block == blocks - 1 else f"d{block + 1}_{outputs[net]}"
        return f"u{block}_{net}"

    ins, outs = sorted(shared) + list(inputs), list(outputs)
    declared = {*ins, *outs}
    nets = {}  # name -> (the pins that drive it, those it drives)
    with open(work / "bench.v", "w") as out:
        out.write(f"module bench ({', '.join(ins + outs)});\n  input {', '.join(ins)};\n  output {', '.join(outs)};\n")
        for block in range(blocks):
            # As tools write a netlist. Without the declarations Layout Engine needs twice the memory to read it.
            used = dict.fromkeys(name(block, net) for _, _, pins in cells for _, net in pins)
            out.writelines(f"  wire {net};\n" for net in used if net not in declared)
            declared.update(used)
            for reference, instance, pins in cells:
                own = [(pin, name(block, net)) for pin, net in pins]
                out.write(f"  {reference} u{block}_{instance} ({', '.join(f'.{pin}({net})' for pin, net in own)});\n")
                for pin, net in own:
                    nets.setdefault(net, ([], []))[pin not in OUTPUTS].append(f"u{block}_{instance}:{pin}")
        out.write("endmodule\n")

    # Each net is a wire from its driver past its loads, a resistor and a capacitor for each:
    # 2 ohm and 0.2 fF for a micrometre, 2 to 40 of them to each pin. A net of many loads has
    # a wire for every ten.
    random_length = random.Random(1)
    with open(work / "bench.spef", "w") as out:
        out.write('*SPEF "IEEE 1481-1998"\n*DESIGN "bench"\n*DATE "none"\n*VENDOR "sta"\n*PROGRAM "tools/bench.py"\n*VERSION "1"\n*DESIGN_FLOW "PIN_CAP NONE"\n'
                  "*DIVIDER /\n*DELIMITER :\n*BUS_DELIMITER [ ]\n*T_UNIT 1 NS\n*C_UNIT 1 FF\n*R_UNIT 1 OHM\n*L_UNIT 1 HENRY\n\n*PORTS\n")
        out.writelines([f"{port} I\n" for port in ins] + [f"{port} O\n" for port in outs])
        for net, (drivers, loads) in nets.items():
            pins = [(f"*P {net} I", net)] * (net in ins) + [(f"*I {pin} O", pin) for pin in drivers] + [(f"*I {pin} I", pin) for pin in loads] + [(f"*P {net} O", net)] * (net in outs)
            if len(pins) < 2:
                continue
            lengths = [random_length.uniform(2, 40) for _ in pins[1:]]
            out.write(f"\n*D_NET {net} {0.2 * sum(lengths):.5g}\n*CONN\n" + "".join(f"{line}\n" for line, _ in pins) + "*CAP\n")
            out.writelines(f"{i} {pins[i][1]} {0.2 * length:.5g}\n" for i, length in enumerate(lengths, 1))
            out.write("*RES\n")
            out.writelines(f"{i} {pins[i - 1 if i % 10 != 1 else 0][1]} {pins[i][1]} {2 * length:.5g}\n" for i, length in enumerate(lengths, 1))
            out.write("*END\n")
    (work / "bench.sdc").write_text("create_clock -name clk -period 2.0 [get_ports clk]\nset_propagated_clock [get_clocks clk]\n"
                                    f"set_input_delay 0.2 -clock clk [get_ports {{{' '.join(port for port in ins if port != 'clk')}}}]\nset_output_delay 0.2 -clock clk [all_outputs]\n"
                                    "set_input_transition 0.02 [all_inputs]\nset_load 0.005 [all_outputs]\n")
    return blocks * len(cells)


def run(shell, data, work, threads, memory=False):
    env = dict(os.environ, STA_BENCH_DATA=str(data), STA_BENCH_WORK=str(work), STA_BENCH_THREADS=str(threads), STA_BENCH_MEMORY=str(int(memory)))
    if memory:  # Layout Engine's allocator gives freed memory back at once, which costs time
        env["MIMALLOC_PURGE_DELAY"] = "0"
    # Layout Engine always allows itself two threads, so one is two on a single processor.
    alone = (lambda: os.sched_setaffinity(0, {min(os.sched_getaffinity(0))})) if threads == 1 else None
    done = subprocess.run([str(shell), str(HERE / "bench.tcl")], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, preexec_fn=alone)
    (work / (f"log_{threads}_memory.txt" if memory else f"log_{threads}.txt")).write_text(done.stdout)
    if done.returncode:
        sys.exit(f"bench.py: the run with {threads} thread(s) failed:\n" + "\n".join(done.stdout.splitlines()[-20:]))
    return {name: float(value) for name, value in re.findall(r"^BENCH (\w+) ([\d.e+-]+)$", done.stdout, re.M)}


def git(*args):
    return subprocess.run(["git", "-C", str(HERE), *args], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True).stdout.strip()


def processor():
    try:
        return re.search(r"model name\s*:\s*(.*)", pathlib.Path("/proc/cpuinfo").read_text())[1]
    except (OSError, TypeError):
        return platform.processor()


def show(result, against):
    earlier = against["runs"] if against else {}
    for threads, values in result["runs"].items():
        print(f"\n{result['cells']} cells, {threads} thread(s)")
        for name, value in values.items():
            before = earlier.get(threads, {}).get(name)
            print(f"  {name:32} {value:12.4g}" + (f"   before {before:12.4g}   {value / before - 1:+7.1%}" if before else ""))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("shell", type=pathlib.Path, help="a Release build's le_shell with sta")
    parser.add_argument("--cells", type=int, default=1000000)
    parser.add_argument("--threads", default="1,8", help="numbers of threads, a process each")
    parser.add_argument("--work", type=pathlib.Path, default=pathlib.Path("build_bench"))
    parser.add_argument("--note", default="")
    parser.add_argument("--out", type=pathlib.Path, help="default: benchmark_results/<date>_<cells>.json")
    parser.add_argument("--against", type=pathlib.Path, help="an earlier result")
    args = parser.parse_args()
    if "STA_BENCH_DATA" not in os.environ:
        sys.exit("bench.py: set STA_BENCH_DATA to the directory of the ISPD22 benchmarks")
    data, work = pathlib.Path(os.environ["STA_BENCH_DATA"]).resolve(), args.work.resolve()
    marker = work / ".sta_bench"
    if work.exists() and any(work.iterdir()) and not marker.exists():
        sys.exit(f"bench.py: {work} has files that aren't a benchmark's: name another directory with --work")
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    marker.touch()
    cells = generate(data, work, args.cells)
    date = datetime.date.today().isoformat()
    result = {"date": date, "commit": git("rev-parse", "HEAD"), "changed": bool(git("status", "--porcelain", "--untracked-files=no")), "note": args.note,
              "processor": processor(), "processors": os.cpu_count(), "system": f"{platform.system()} {platform.release()}", "cells": cells,
              "runs": {threads: run(args.shell.resolve(), data, work, int(threads)) for threads in args.threads.split(",")}}
    # Memory apart, with as many threads as the last.
    result["runs"][args.threads.split(",")[-1]] |= run(args.shell.resolve(), data, work, int(args.threads.split(",")[-1]), memory=True)
    out = args.out or HERE.parent / "benchmark_results" / f"{date}_{cells}.json"
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(result, indent=2) + "\n")
    show(result, json.loads(args.against.read_text()) if args.against else None)
    print(f"\nwritten to {out}")


if __name__ == "__main__":
    main()
