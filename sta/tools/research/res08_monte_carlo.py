#!/usr/bin/env python3
"""RES-08: does statistical timing give the spread that Monte-Carlo SPICE gives?

Chains of ten SKY130 cells, from an input to an output, with STA's own decks of them:
`<path>_path.sp` is the whole path and `<path>_s<n>.sp` one stage of it alone, with the
transition time STA gives it. The transistors' mismatch models are on, so that every run of
a deck draws other transistors. Then

  measured    the deviation of the whole path's arrival
  by stages   the root of the sum of the squares of its stages' own deviations: what
              statistical timing gives with perfect tables, since a stage's deviation is that at a
              nominal transition and nothing carries over from one stage to the next
  by ratio    the same with one ratio of deviation to delay for each cell and output edge, as StaCellVariation has it
  carried     by stages, and each stage's transition deviates with its delay and carries over
              into the next stage, by the slopes that the path's own runs show

Steps, each of which keeps what it made in --work:

  design   writes chains.v and chains.spef
  decks    makes the decks with le_shell (--shell), at each corner
  run      simulates each deck --runs times with ngspice, --jobs at once
  report   prints the comparison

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

# Name, the section of the models, the library, its temperature.
CORNERS = {
    "typical": ("tt", "sky130_fd_sc_hd__tt_025C_1v80", 25),
    "slow": ("ss", "sky130_fd_sc_hd__ss_n40C_1v28", -40),
}
HI, LO = "hi", "lo"
# A cell: its input on the path, its output, its other inputs.
INV = lambda size: (f"inv_{size}", "A", "Y", {})
MIXED = [("nand2_1", "A", "Y", {"B": HI}), INV(1), ("nor2_1", "A", "Y", {"B": LO}), ("a21oi_1", "A1", "Y", {"A2": HI, "B1": LO}),
         ("o21ai_1", "A1", "Y", {"A2": LO, "B1": HI}), ("buf_1", "A", "X", {}), ("xor2_1", "A", "X", {"B": LO}),
         ("mux2_1", "A0", "X", {"A1": LO, "S": LO}), ("nand3_1", "A", "Y", {"B": HI, "C": HI}), ("clkbuf_1", "A", "X", {})]
STRONG = [INV(4), ("nand2_4", "A", "Y", {"B": HI}), ("buf_4", "A", "X", {}), ("nor2_4", "A", "Y", {"B": LO}), INV(4)] * 2
# Name, cells, wire capacitance of each net (fF).
CHAINS = {"small": ([INV(1)] * 10, 5), "mixed": (MIXED, 5), "strong": (STRONG, 40), "loaded": ([INV(1)] * 10, 50)}


def design(work):
    modules, body, ports, spef = {}, [], [], []
    for chain, (cells, cap) in CHAINS.items():
        ports += [f"input {chain}_in", f"output {chain}_out"]
        for i, (cell, pin, out, others) in enumerate(cells):
            net = lambda n: f"{chain}_in" if n == 0 else f"{chain}_out" if n == len(cells) else f"{chain}_n{n}"
            pins = {pin: net(i), out: net(i + 1), **others}
            modules[cell] = [p for p in pins if p != out], out
            body.append(f"  sky130_fd_sc_hd__{cell} {chain}_u{i + 1} ({', '.join(f'.{p}({n})' for p, n in pins.items())});")
            if i + 1 < len(cells):
                body.insert(0, f"  wire {net(i + 1)};")
                load = f"{chain}_u{i + 2}:{cells[i + 1][1]}"
                spef.append(f"*D_NET {net(i + 1)} {cap}\n*CONN\n*I {chain}_u{i + 1}:{out} O\n*I {load} I\n*CAP\n1 {chain}_u{i + 1}:{out} {cap / 2}\n"
                            f"2 {load} {cap / 2}\n*RES\n1 {chain}_u{i + 1}:{out} {load} 100\n*END\n")
    text = f"module chains (input {HI}, {LO}, {', '.join(ports)});\n" + "\n".join(body) + "\nendmodule\n"
    text += "".join(f"module sky130_fd_sc_hd__{cell} (input {', '.join(ins)}, output {out});\nendmodule\n" for cell, (ins, out) in modules.items())
    (work / "chains.v").write_text(text)
    (work / "chains.spef").write_text('*SPEF "IEEE 1481-1998"\n*DESIGN "chains"\n*DATE "none"\n*VENDOR "sta"\n*PROGRAM "res08"\n*VERSION "1"\n*DESIGN_FLOW "PIN_CAP NONE"\n'
                                      "*DIVIDER /\n*DELIMITER :\n*BUS_DELIMITER [ ]\n*T_UNIT 1 NS\n*C_UNIT 1 FF\n*R_UNIT 1 OHM\n*L_UNIT 1 HENRY\n\n" + "\n".join(spef))


DECKS = """
set P {pdk}
read_liberty $P/sky130/sky130A/libs.ref/sky130_fd_sc_hd/lib/{library}.lib
create_library -name work
read_verilog -netlist -library work {work}/chains.v
current_schematic [get_schematics -of design:chains]
create_rc_corner -name typ
read_spef -rc_corner rc_corner:typ {work}/chains.spef
create_sta_mode -name default
create_sta_corner -name c -library_names {library} -temperature {temperature}
{variations}
create_sta_scenario -name s -mode sta_mode:default -corner sta_corner:c
sta_bind -top design:chains
sta_sdc_eval {{
    create_clock -name clk -period 100
    set_case_analysis 1 [get_ports hi]
    set_case_analysis 0 [get_ports lo]
    set_input_transition 0.05 [get_ports *_in]
    set_input_delay 0 -clock clk [get_ports *_in]
    set_output_delay 0 -clock clk [all_outputs]
    set_load 0.01 [all_outputs]
}}
sta_run -count 100 -per_endpoint 2 -check setup
{then}
exit
"""
WRITE = """create_sta_spice_setup -name mm -simulator NGSPICE -cell_netlists [list $P/sky130-extracted/cells.spice]
create_sta_spice_model -setup sta_spice_setup:mm -file {models} -section {section}
sta_write_spice_decks -setup mm -paths [get_sta_paths] -dir {decks} -type {{path stage}}
sta_run_spice_library_check -setup mm -libraries {library} -cells {{*__inv_1 *__inv_4 *__buf_1 *__nand2_1 *__nor2_1}} -points diagonal -type arc -dir {decks}_cells"""


def shell(args, corner, then, variations=""):
    section, library, temperature = CORNERS[corner]
    script = args.work / f"{corner}.tcl"
    script.write_text(DECKS.format(pdk=args.pdk, library=library, work=args.work, temperature=temperature, variations=variations, then=then))
    done = subprocess.run([args.shell, script], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if done.returncode or "rror" in done.stdout:
        raise SystemExit(done.stdout)
    return done.stdout


def decks(args):
    text = (args.pdk / "sky130-extracted" / "models.spice").read_text()
    models = args.work / "models.spice"  # with each transistor's own deviation
    models.write_text(text.replace("mc_mm_switch=0", "mc_mm_switch=1").replace('"../', f'"{args.pdk}/'))
    for corner in CORNERS:
        shell(args, corner, WRITE.format(models=models, section=CORNERS[corner][0], library=CORNERS[corner][1], decks=args.work / corner))


def simulate(deck, seed):
    """What one run of a deck measures: name -> seconds."""
    text = deck.read_text().split("\n", 1)
    with tempfile.TemporaryDirectory(dir=deck.parent) as own:
        file = pathlib.Path(own) / "deck.sp"
        file.write_text(f"{text[0]}\n.option seed={seed}\n{text[1]}")
        done = subprocess.run(["ngspice", "-b", file.name], cwd=own, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                              env={**os.environ, "OMP_NUM_THREADS": "1"})
    return {name: float(value) for name, value in re.findall(r"^([ads]_\d+)\s*=\s*(\S+) targ", done.stdout, re.M)}


def run(args):
    jobs = []
    for corner in CORNERS:
        for deck in sorted([*(args.work / corner).glob("*.sp"), *(args.work / f"{corner}_cells").glob("*.sp")]):
            wanted = args.runs * 4 if deck.stem.endswith("_path") else args.runs
            results = deck.with_suffix(".json")
            done = len(json.loads(results.read_text())) if results.exists() else 0
            if done < wanted:
                jobs.append((deck, results, done, wanted))
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for at, (deck, results, done, wanted) in enumerate(jobs, 1):
            # Decks have seeds of their own, or a stage would be the same transistors as another's.
            first = random.Random(f"{deck.parent.name}/{deck.name}").randrange(1, 10**9)
            found = json.loads(results.read_text()) if done else []
            # Kept every few minutes, so that a stop loses little.
            for part in range(done, wanted, 10 * args.jobs):
                found += pool.map(lambda i: simulate(deck, first + i), range(part, min(part + 10 * args.jobs, wanted)))
                results.write_text(json.dumps(found))
            print(f"{at} of {len(jobs)}: {deck.parent.name}/{deck.name}", flush=True)


def results(deck):
    """A deck's runs, without those in which something wasn't measured."""
    runs = json.loads(deck.with_suffix(".json").read_text())
    names = max(runs, key=len).keys()
    whole = [run for run in runs if run.keys() == names]
    if len(whole) < 0.99 * len(runs):
        raise SystemExit(f"{deck}: {len(runs) - len(whole)} of {len(runs)} runs have results missing")
    return whole


def skewness(values):
    mean, deviation = statistics.fmean(values), statistics.stdev(values)
    return statistics.fmean(((v - mean) / deviation) ** 3 for v in values)


def last(run, quantity):
    return run[f"{quantity}_{max(int(name[2:]) for name in run if name[0] == quantity)}"]


def cell_ratios(work, corner):
    """Each cell's deviations as a part of its delay: cell -> [(input transition, load, output edge, ratio)] at points of its tables."""
    points = {}
    for deck in sorted((work / f"{corner}_cells").glob("*.sp")):
        header = deck.read_text()[:600]
        cell, slew, load = re.search(r"Cell sky130_fd_sc_hd__(\w+) of.*slew (\S+) s, load (\S+) F", header).groups()
        edge = re.search(r"deck: .* to \S+ (\w+)", header)[1]
        delays = [run["d_0"] for run in results(deck)]
        points.setdefault(cell, []).append((float(slew), float(load), edge, statistics.stdev(delays) / statistics.fmean(delays)))
    return points


def carried(path, stages):
    """The arrival's deviation when a stage's transition deviates in step with its delay and carries over into the next stage."""
    arrival = common = transition = 0.0  # the arrival's variance, its covariance with the transition, the transition's variance
    for i, stage in enumerate(stages, 1):
        delay, slew = (statistics.stdev(last(run, quantity) for run in stage) for quantity in "ds")
        by_delay = by_slew = 0.0
        if i > 1:
            came = [run[f"s_{2 * i - 1}"] for run in path]
            took = [run[f"d_{2 * i}"] + run[f"d_{2 * i + 1}"] for run in path]
            by_delay = statistics.linear_regression(came, took).slope
            by_slew = statistics.linear_regression(came, [run[f"s_{2 * i + 1}"] for run in path]).slope
        arrival, common, transition = (arrival + 2 * by_delay * common + by_delay**2 * transition + delay**2,
                                       by_slew * common + by_delay * by_slew * transition + delay * slew,
                                       by_slew**2 * transition + slew**2)
    return math.sqrt(arrival)


def report(args):
    for corner in CORNERS:
        points = cell_ratios(args.work, corner)
        print(f"\n{corner}: deviation as a part of the delay, along the diagonal of the cell's tables")
        for cell, found in points.items():
            for edge in ("fall", "rise"):
                by_slew = {}
                for slew, _, to, ratio in found:
                    if to == edge:
                        by_slew.setdefault(slew, []).append(ratio)
                print(f"  {cell:9} {edge}" + "".join(f"  {1e9 * slew:5.3f} ns {100 * statistics.fmean(ratios):5.1f} %" for slew, ratios in sorted(by_slew.items())))
        # One ratio for each cell and edge, without the slowest transition: a delay there can be near zero or below it.
        slowest = max(slew for found in points.values() for slew, *_ in found)
        ratios = {(cell, edge): statistics.fmean(ratio for slew, _, to, ratio in found if slew < slowest and to == edge) for cell, found in points.items() for edge in ("fall", "rise")}
        print("  one ratio for each: " + ", ".join(f"{cell} {edge} {100 * ratio:.1f} %" for (cell, edge), ratio in ratios.items()))
        print(f"\n{corner}: paths, in ps{'':14}  STA   mean  sigma  stages  error  carried   error  by ratio  correlation  skewness  99.87 % less mean, in sigmas")
        for deck in sorted((args.work / corner).glob("*_path.sp")):
            path = results(deck)
            header = deck.read_text()
            chain = re.search(r"deck: (\w+?)_in (\w+)", header).groups()
            nominal = float(re.findall(r"a_\d+ = (\S+) arrival", header)[-1])
            count = len(list(deck.parent.glob(deck.stem.replace("_path", "_s") + "*.sp"))) - 1  # without stage 1, the input port
            stages = [results(deck.with_name(deck.name.replace("_path", f"_s{i + 1}"))) for i in range(1, count + 1)]
            arrivals = [last(run, "a") for run in path]
            deviation = statistics.stdev(arrivals)
            by_stages = math.sqrt(sum(statistics.variance(last(run, "d") for run in stage) for stage in stages))
            cells, instances = CHAINS[chain[0]][0], re.findall(r"d_\d+ = (\S+) delay \S+/\S+ \w+ to \w+_u(\d+)/[XY] (\w+)", header)
            known = [(ratios.get((cells[int(at) - 1][0], edge)), float(delay)) for delay, at, edge in instances]
            by_ratio = f"{1e12 * math.sqrt(sum((ratio * delay) ** 2 for ratio, delay in known)):6.1f}" if all(ratio for ratio, _ in known) else "     -"
            # What the stages' delays within the path have in common with the next one's.
            within = [[run[f"d_{2 * i}"] + run.get(f"d_{2 * i + 1}", 0) for run in path] for i in range(1, count + 1)]
            common = statistics.fmean(statistics.correlation(a, b) for a, b in zip(within, within[1:]))
            tail = sorted(arrivals)[math.ceil(0.99865 * len(arrivals)) - 1]
            print(f"  {chain[0]:7} {chain[1]:5} {len(path):5} runs {1e12 * nominal:12.0f} {1e12 * statistics.fmean(arrivals):6.0f} {1e12 * deviation:6.1f} {1e12 * by_stages:7.1f}"
                  f" {100 * (by_stages / deviation - 1):5.1f} % {1e12 * carried(path, stages):7.1f} {100 * (carried(path, stages) / deviation - 1):5.1f} % {by_ratio:>8} {common:11.2f} {skewness(arrivals):10.2f} {(tail - statistics.fmean(arrivals)) / deviation:10.2f}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("steps", nargs="+", choices=["design", "decks", "run", "report"])
    parser.add_argument("--work", type=pathlib.Path, default=pathlib.Path("build_mc"))
    parser.add_argument("--shell", help="le_shell with sta, for decks")
    parser.add_argument("--runs", type=int, default=500, help="of a stage or a cell; a path has four times as many")
    parser.add_argument("--jobs", type=int, default=os.cpu_count())
    args = parser.parse_args()
    args.work = args.work.resolve()
    args.work.mkdir(parents=True, exist_ok=True)
    args.pdk = pathlib.Path(os.environ["STA_PDK_DIR"]).resolve() if "decks" in args.steps else None
    for step in args.steps:
        {"design": lambda _: design(args.work), "decks": decks, "run": run, "report": report}[step](args)


if __name__ == "__main__":
    main()
