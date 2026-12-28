#!/usr/bin/env python3
"""Compare two builds of SPSC-Queue-Benchmark and say which one is faster.

  horse_race_queue_improvements.py --self --a OLD --b OLD_ALIGNED --cores 0,1
      --csv noise.csv
  horse_race_queue_improvements.py --a OLD --b NEW --cores 0,1 --noise noise.csv

README.md in this folder explains when to use it and how to build the programs.

OLD_ALIGNED is a second build of the old header, for example with the flags
-falign-functions=64 -falign-loops=64. The position of the machine code alone
can change a case by a few percent, which OLD against OLD does not show. For the
same reason, build OLD and NEW with the same flags and include paths.

Each pair runs both programs in fresh processes, in random order and with the
same positions of the queues in memory. A ratio above 1 means that B is faster.
A case is only called faster or slower if its 95 % interval excludes 1 and the
effect is larger than 2 % and than the noise of that case in the --self run.

--cases takes queue/storage/test/capacity/message, each * or a list of values,
for example 'dro/stack/blocking/*/8,64' or 'dro/heap/blocking/*/string'.
"""
import argparse
import csv
import filecmp
import itertools
import math
import os
import random
import re
import statistics
import subprocess
import sys
import time

MIN_EFFECT = math.log(1.02)
RESAMPLES = 5000
FILTERS = "queue", "storage", "test", "capacity", "message"
BUSY = 0.05  # a core that is busy for more than this disturbs the benchmark


def parse_arguments():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    add = parser.add_argument
    add("--a", required=True, metavar="BIN", help="the old program")
    add("--b", metavar="BIN", help="the new program")
    add("--self", action="store_true", dest="same",
        help="measure the noise: B is A, or another build of the same header")
    add("--cores", required=True, metavar="CONSUMER,PRODUCER")
    add("--pairs", type=int, default=21)
    add("--reps", type=int, default=3, help="measurements of a case in each process")
    add("--set", default="decision", choices=("decision", "default", "full"))
    add("--cases", metavar="PATTERN", help="instead of --set, see above")
    add("--csv", metavar="OUT", help="write the raw samples")
    add("--noise", metavar="FILE", help="--csv file of a --self run")
    add("--seed", type=int, default=1, help="for the order within the pairs")
    args = parser.parse_args()
    args.cores = args.cores.split(",")
    args.b = args.b or (args.a if args.same else None)
    if not args.b:
        parser.error("--b is missing")
    if not args.same and filecmp.cmp(args.a, args.b, shallow=False):
        parser.error("A and B are the same program (use --self to measure noise)")
    if len(args.cores) != 2 or not all(core.isdigit() for core in args.cores):
        parser.error("--cores needs two numbers, such as 0,1")
    if args.pairs < 6:
        parser.error("an interval needs at least 6 pairs")
    args.selection = [f"--set={args.set}"]
    if args.cases:
        values = args.cases.split("/")
        if len(values) != len(FILTERS):
            parser.error("--cases needs " + "/".join(FILTERS))
        args.selection = ["--set=full", *map("--{}={}".format, FILTERS, values)]
    return args


def l3_group(core):
    """Returns the cores that share the L3 cache of `core`, itself included."""
    try:
        with open(f"/sys/devices/system/cpu/cpu{core}/cache/index3/shared_cpu_list",
                  encoding="ascii") as file:
            ranges = [part.split("-") for part in file.read().strip().split(",")]
    except OSError:
        print(f"WARNING: cannot find the L3 group of core {core}")
        return {int(core)}
    return {cpu for ends in ranges for cpu in range(int(ends[0]), int(ends[-1]) + 1)}


def cpu_times():
    """Returns {cpu: (busy, total)} in clock ticks."""
    with open("/proc/stat", encoding="ascii") as file:
        lines = [line.split() for line in file if re.match(r"cpu\d", line)]
    times = {int(name[3:]): [int(field) for field in fields[:8]]
             for name, *fields in lines}
    return {cpu: (sum(t) - t[3] - t[4], sum(t)) for cpu, t in times.items()}


def warn_if_busy(cpus, before, when):
    after = cpu_times()
    for cpu in sorted(cpus & before.keys() & after.keys()):
        busy, total = (new - old for new, old in zip(after[cpu], before[cpu]))
        if busy > BUSY * total:
            print(f"WARNING: core {cpu} on the same L3 cache was "
                  f"{100 * busy / total:.0f} % busy {when}", flush=True)


def run(program, args, seed):
    """Runs one process. Returns its comment lines and its rows."""
    result = subprocess.run(
        [os.path.abspath(program), *args.cores, "--csv", f"--reps={args.reps}",
         f"--seed={seed}", *args.selection],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=False)
    if result.returncode:
        sys.exit(f"{program} failed with status {result.returncode}\n{result.stderr}")
    lines = result.stdout.splitlines()
    comments = [line for line in lines if line.startswith("#")]
    return comments, list(csv.DictReader(l for l in lines if not l.startswith("#")))


def measure(args, rng, neighbours):
    """Returns the comment lines and the raw samples, in the order of the runs."""
    orders = (["AB", "BA"] * args.pairs)[:args.pairs]
    rng.shuffle(orders)
    rows = []
    comments = {}
    for pair, order in enumerate(orders):
        before = cpu_times()
        for name in order:
            lines, results = run(args.a if name == "A" else args.b, args, pair + 1)
            if name not in comments:  # the machine is described only once
                comments[name] = [f"# {name}: {vars(args)[name.lower()]}",
                                  *(lines[:1] if comments else lines)]
                print("\n".join(comments[name]), flush=True)
            rows += [{"pair": pair, "order": order, "program": name, **row}
                     for row in results]
        if pair == 0:
            log_ratios(rows, "the first pair")  # stops now if A and B differ
        warn_if_busy(neighbours, before, f"during pair {pair + 1}")
    if comments["A"][1] != comments["B"][1]:
        print("WARNING: A and B were built with different compilers")
    return comments["A"] + comments["B"], rows


def log_ratios(rows, source):
    """Returns {case: [log(time of A / time of B) for each pair]}.

    Stops unless every case has exactly one sample for each pair, repetition and
    program, and its queues held the same number of messages in all of them.
    """
    samples, holds = {}, {}
    try:
        for row in rows:
            case, ns = row["case"], float(row["ns"])
            key = case, int(row["pair"]), int(row["rep"]), row["program"]
            if key in samples or not 0 < ns < math.inf:
                sys.exit(f"{source}: duplicate or impossible sample {key}: {ns} ns")
            if holds.setdefault(case, int(row["holds"])) != int(row["holds"]):
                sys.exit(f"{source}: {case} was measured with different capacities")
            samples[key] = ns
    except (KeyError, TypeError, ValueError) as error:
        sys.exit(f"{source}: bad row, {error!r}")
    pairs, reps = (sorted({key[part] for key in samples}) for part in (1, 2))
    expected = set(itertools.product(holds, pairs, reps, "AB"))
    if not samples or expected != samples.keys():
        sys.exit(f"{source}: missing or unexpected samples, such as "
                 f"{min(expected ^ samples.keys(), default='every one')}")
    # The same repetition of A and B had the same position in memory
    return {case: [statistics.median(math.log(samples[case, pair, rep, "A"] /
                                              samples[case, pair, rep, "B"])
                                     for rep in reps) for pair in pairs]
            for case in holds}


def groups_of(cases):
    """Returns {name: cases} for all cases together and for each test."""
    groups = {"geomean of all": list(cases)}
    for test in ("blocking", "try", "roundtrip"):
        members = [case for case in cases if f"/{test}/" in case]
        if len(members) < len(cases):
            groups[f"geomean of {test}"] = members
    return {name: members for name, members in groups.items() if len(members) > 1}


def estimate(ratios, groups):
    """Returns {name: (effect, low, high)} for each case and group, as logarithms.

    The effect of a case is the median over the pairs, that of a group is the
    mean over its cases. The bootstrap resamples whole pairs, because the cases
    of one pair were measured together.
    """
    def effects(pairs):
        medians = {case: statistics.median([values[pair] for pair in pairs])
                   for case, values in ratios.items()}
        return medians | {name: statistics.fmean(medians[case] for case in members)
                          for name, members in groups.items()}

    pairs = range(len(next(iter(ratios.values()), ())))
    rng = random.Random(1)
    resamples = [effects(rng.choices(pairs, k=len(pairs))) for _ in range(RESAMPLES)]
    result = {}
    for name, effect in effects(pairs).items():
        cuts = statistics.quantiles([sample[name] for sample in resamples], n=40)
        result[name] = effect, cuts[0], cuts[-1]  # 2.5 % and 97.5 %
    return result


def read_noise(path):
    """Returns the log ratios of a --self run."""
    with open(path, encoding="utf-8") as file:
        if file.readline() != "# self\n":
            sys.exit(f"{path} is not the --csv file of a --self run")
        return log_ratios(csv.DictReader(line for line in file if line[0] != "#"), path)


def noise_of(self_ratios, cases, groups):
    """Returns {name: the largest effect that the --self run cannot exclude}, only
    for the compared cases, and for the groups of which it has every case."""
    ratios = {case: self_ratios[case] for case in cases if case in self_ratios}
    covered = {name: members for name, members in groups.items()
               if ratios.keys() >= set(members)}
    return {name: max(-low, high)
            for name, (_, low, high) in estimate(ratios, covered).items()}


def report(rows, self_ratios):
    ratios = log_ratios(rows, "the samples")
    groups = groups_of(ratios)
    noise = noise_of(self_ratios, ratios, groups) if self_ratios else {}
    typical = {}
    for row in rows:
        typical.setdefault((row["case"], row["program"]), []).append(float(row["ns"]))
    print(f"\n{'case':36} {'A ns':>8} {'B ns':>8} {'B vs A':>7} "
          f"{'95 % interval':>15} {'noise':>6}  verdict")
    for name, (effect, low, high) in estimate(ratios, groups).items():
        a, b = (f"{statistics.median(typical[name, program]):8.2f}"
                if name in ratios else " " * 8 for program in "AB")
        known = f"{100 * math.expm1(noise[name]):5.1f}%" if name in noise else "     ?"
        verdict = "no difference"
        if self_ratios and name not in noise:
            verdict = "UNKNOWN, not in the noise file"
        elif low * high > 0 and abs(effect) > max(MIN_EFFECT, noise.get(name, 0)):
            verdict = "faster" if effect > 0 else "slower"
        print(f"{name:36} {a} {b} {math.exp(effect):7.3f} "
              f"{math.exp(low):7.3f}-{math.exp(high):.3f} {known}  {verdict}")


def main():
    args = parse_arguments()
    self_ratios = read_noise(args.noise) if args.noise else None
    group = l3_group(args.cores[0]) | l3_group(args.cores[1])
    # Keep this script away from them, if there are any others
    os.sched_setaffinity(0, os.sched_getaffinity(0) - group or os.sched_getaffinity(0))
    print("load average at the start:", *os.getloadavg())
    before = cpu_times()
    time.sleep(0.5)
    warn_if_busy(group, before, "before the start")
    start = time.monotonic()
    neighbours = group - set(map(int, args.cores))
    comments, rows = measure(args, random.Random(args.seed), neighbours)
    print(f"{args.pairs} pairs in {time.monotonic() - start:.0f} s")
    print("load average at the end:", *os.getloadavg())
    if args.csv:
        with open(args.csv, "w", encoding="utf-8", newline="") as file:
            file.write("\n".join(["# self"] * args.same + comments) + "\n")
            writer = csv.DictWriter(file, rows[0].keys(), lineterminator="\n")
            writer.writeheader()
            writer.writerows(rows)
    if not args.noise:
        print("WARNING: without --noise, a noisy case can get a wrong verdict")
    report(rows, self_ratios)


if __name__ == "__main__":
    main()
