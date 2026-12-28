#!/usr/bin/env python3
"""Race two versions of the queue and say which one is faster.

  horse_race_queue_improvements.py --old-program OLD --new-program NEW
      --old-program-aligned OLD_ALIGNED --cores 2,3

All three programs are builds of benchmarks/spsc-queue-benchmark.cpp. OLD and
OLD_ALIGNED use the same old header, so any difference between them is noise.
README.md in this folder explains how to build them and how to read the result.
"""
import argparse
import csv
import math
import os
import random
import statistics
import subprocess
import sys
import time

SMALLEST_CHANGE_THAT_COUNTS = 0.02
CHANCE_THAT_RANGE_IS_WRONG = 0.05
REPETITIONS_PER_ROUND = 3
FEWEST_ROUNDS = 6  # fewer cannot give a 95 % range
BUSY_CORE_LIMIT = 0.05


def parse_arguments():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--old-program", required=True)
    parser.add_argument("--old-program-aligned", required=True)
    parser.add_argument("--new-program", required=True)
    parser.add_argument("--cores", required=True, metavar="CONSUMER,PRODUCER")
    parser.add_argument("--rounds", type=int, default=21)
    parser.add_argument("--benchmark-options", default="--set=decision",
                        help='for example --benchmark-options="--set=full --test=try"')
    arguments = parser.parse_args()
    if arguments.rounds < FEWEST_ROUNDS:
        parser.error(f"--rounds must be at least {FEWEST_ROUNDS}")
    return arguments


def read_core_times(core):
    """Returns the idle time and the total time of a core since the machine started."""
    with open("/proc/stat", encoding="ascii") as file:
        for line in file:
            name, *times = line.split()
            if name == f"cpu{core}":
                times = [int(value) for value in times]
                return times[3] + times[4], sum(times)
    sys.exit(f"error: there is no core {core}")


def warn_about_busy_cores(cores):
    times_before = [read_core_times(core) for core in cores]
    time.sleep(0.5)
    for core, (idle_before, total_before) in zip(cores, times_before):
        idle_after, total_after = read_core_times(core)
        busy = 1 - (idle_after - idle_before) / (total_after - total_before)
        if busy > BUSY_CORE_LIMIT:
            print(f"WARNING: another program uses {busy:.0%} of core {core}, "
                  "so the results may be wrong")


def run_benchmark(program, cores, round_number, benchmark_options):
    """Returns {case: [nanoseconds per message, for each repetition]}."""
    # The seed decides where the queues are in memory. All programs get the same
    # positions in a round, and other ones in the next round.
    command = [os.path.abspath(program), *cores, "--csv", f"--seed={round_number}",
               f"--reps={REPETITIONS_PER_ROUND}", *benchmark_options.split()]
    process = subprocess.run(command, capture_output=True, text=True, check=False)
    if process.returncode != 0:
        sys.exit(f"error: {program} failed\n{process.stderr}")
    table = [line for line in process.stdout.splitlines() if not line.startswith("#")]
    nanoseconds_by_case = {}
    for row in csv.DictReader(table):
        nanoseconds_by_case.setdefault(row["case"], []).append(float(row["ns"]))
    return nanoseconds_by_case


def race(programs, cores, number_of_rounds, benchmark_options):
    """Runs every program once in each round.

    Takes {name: program}. Returns {name: [result of run_benchmark, for each round]}.
    """
    results = {name: [] for name in programs}
    for round_number in range(1, number_of_rounds + 1):
        print(f"round {round_number} of {number_of_rounds}", file=sys.stderr)
        random_order = random.sample(list(programs), len(programs))
        for name in random_order:
            results[name].append(run_benchmark(
                programs[name], cores, round_number, benchmark_options))
    if not (results["old"][0].keys() == results["old aligned"][0].keys()
            == results["new"][0].keys()):
        sys.exit("error: the programs were not built from the same benchmark")
    return results


def speedup_in_each_round(old_rounds, new_rounds, case):
    """Returns how many times faster the new program was, for each round."""
    return [statistics.median(old / new for old, new in zip(old_round[case],
                                                            new_round[case]))
            for old_round, new_round in zip(old_rounds, new_rounds)]


def average_of_all_cases(speedups_by_case):
    """Returns the average speedup of all cases, for each round."""
    return [statistics.geometric_mean(speedups_of_one_round)
            for speedups_of_one_round in zip(*speedups_by_case.values())]


def chance_of_at_most(heads, tosses):
    """Returns the chance to get at most this many heads when tossing a coin."""
    return sum(math.comb(tosses, count) for count in range(heads + 1)) / 2**tosses


def median_and_range(values):
    """Returns the median, and the range that contains the true median with a
    probability of at least 95 %.

    A value is above or below the true median with the same chance, like heads or
    tails. This tells how many values to leave out at both ends of the range.
    """
    left_out = 0
    while 2 * chance_of_at_most(left_out + 1, len(values)) <= CHANCE_THAT_RANGE_IS_WRONG:
        left_out += 1
    ordered = sorted(values)
    return statistics.median(ordered), ordered[left_out], ordered[-1 - left_out]


def decide_verdict(speedup, lowest, highest, noise):
    change = max(speedup, 1 / speedup) - 1
    if lowest <= 1 <= highest or change <= max(SMALLEST_CHANGE_THAT_COUNTS, noise):
        return "no difference"
    return "faster" if speedup > 1 else "slower"


def print_result(name, new_speedups, aligned_speedups):
    speedup, lowest, highest = median_and_range(new_speedups)
    _, lowest_noise, highest_noise = median_and_range(aligned_speedups)
    noise = max(1 / lowest_noise, highest_noise) - 1
    verdict = decide_verdict(speedup, lowest, highest, noise)
    print(f"{name:36}  {speedup:6.2f}x  {lowest:5.2f} to {highest:5.2f}  "
          f"{noise:6.1%}  {verdict}")


def main():
    arguments = parse_arguments()
    cores = arguments.cores.split(",")
    warn_about_busy_cores(cores)
    programs = {"old": arguments.old_program,
                "old aligned": arguments.old_program_aligned,
                "new": arguments.new_program}
    results = race(programs, cores, arguments.rounds, arguments.benchmark_options)

    print(f"{'case':36}  {'speedup':>7}  {'95 % range':>13}  {'noise':>6}  verdict")
    new_speedups = {}
    aligned_speedups = {}
    for case in results["old"][0]:
        new_speedups[case] = speedup_in_each_round(
            results["old"], results["new"], case)
        aligned_speedups[case] = speedup_in_each_round(
            results["old"], results["old aligned"], case)
        print_result(case, new_speedups[case], aligned_speedups[case])
    print_result("average of all cases", average_of_all_cases(new_speedups),
                 average_of_all_cases(aligned_speedups))


if __name__ == "__main__":
    main()
