# Utilities

Tools for people who work on the queue. You don't need them to use it, and the tests and CI don't run them.

## horse_race_queue_improvements.py

Races two versions of the queue against each other and says which one is faster.

### Why it is here

One run of the benchmark can't show whether a change to the header made the queue faster. The same header can give very different numbers from one run to the next, because the result depends on the timing of the two threads, on where the queue is in memory and on where the compiler puts the code.

This script runs the old and the new version many times, in random order, and only calls a case faster or slower if the difference is larger than the noise. Use it before you merge a change that is meant to make the queue faster, and run it on more than one CPU if you can. A change can win on one CPU and lose on another.

### How to use it

It needs Linux and Python 3.8 or higher, without extra packages. Run these commands from the root of the repository. They compare the header on `main` with the one in your working tree.

1. Build the benchmark three times: with the old header, with the old header and aligned code, and with the new header. The second build shows how much the result changes when only the position of the code changes.

   ```
   mkdir -p /tmp/race/dro
   git show main:include/dro/spsc-queue.hpp > /tmp/race/dro/spsc-queue.hpp

   FLAGS="-std=c++20 -O3 -DNDEBUG -pthread"
   BENCHMARK=benchmarks/spsc-queue-benchmark.cpp
   g++ $FLAGS -I /tmp/race $BENCHMARK -o /tmp/race/old
   g++ $FLAGS -I /tmp/race -falign-functions=64 -falign-loops=64 $BENCHMARK -o /tmp/race/old-aligned
   g++ $FLAGS -I include $BENCHMARK -o /tmp/race/new
   ```

2. Race them. This takes about two minutes:

   ```
   python3 utilities/horse_race_queue_improvements.py --old-program /tmp/race/old --old-program-aligned /tmp/race/old-aligned --new-program /tmp/race/new --cores 2,3
   ```

`--cores` takes the consumer core and the producer core. Use two isolated cores that share an L3 cache.

By default it runs the main cases. To choose others, pass options to the benchmark, for example `--benchmark-options="--set=full --queue=dro --test=try --message=8,64"`. Keep `--queue=dro`, or other installed queues are measured too and count towards the average.

### How to read the result

| Column | Meaning |
|---|---|
| `case` | queue / storage / test / slots / message size in bytes |
| `speedup` | how many times faster the new version is, so 1.10x is 10 % faster and 0.90x is slower |
| `95 % range` | the range in which the real speedup probably lies |
| `noise` | how much the two builds of the old version differ |
| `verdict` | `faster` or `slower` only if the range excludes 1 and the difference is larger than 2 % and than the noise |

If a case is slower, build the new version with the two `-falign` flags too and race it against the aligned old version. If the difference is gone, it probably came from where the compiler put the code and not from your change.
