# Utilities

Tools for people who work on the queue. You don't need them to use it, and the tests and CI don't run them.

## horse_race_queue_improvements.py

Races two versions of the queue against each other and says which one is faster.

### Why it is here

One run of the benchmark can't show whether a change to the header made the queue faster. The same header can give very different numbers from one run to the next, because the result depends on the timing of the two threads, on where the queue is in memory and on where the compiler puts the code.

This script runs the old and the new version in pairs, in random order, and only calls a case faster or slower if the difference is larger than the noise. Use it before you merge a change that is meant to make the queue faster, and run it on more than one CPU if you can. A change can win on one CPU and lose on another.

### How to use it

It needs Linux and Python 3.9 or higher, without extra packages. Run these commands from the root of the repository. They compare the header on `main` with the one in your working tree.

1. Build the benchmark with the old header, with the old header and aligned code, and with the new header:

   ```
   mkdir -p /tmp/race/old/dro
   git show main:include/dro/spsc-queue.hpp > /tmp/race/old/dro/spsc-queue.hpp

   FLAGS="-std=c++20 -O3 -DNDEBUG -pthread"
   SOURCE=benchmarks/spsc-queue-benchmark.cpp
   g++ $FLAGS -I /tmp/race/old $SOURCE -o /tmp/race/old-benchmark
   g++ $FLAGS -falign-functions=64 -falign-loops=64 -I /tmp/race/old $SOURCE -o /tmp/race/old-aligned
   g++ $FLAGS -I include $SOURCE -o /tmp/race/new-benchmark
   ```

2. Measure the noise by racing the old header against itself:

   ```
   python3 utilities/horse_race_queue_improvements.py --self --a /tmp/race/old-benchmark --b /tmp/race/old-aligned --cores 2,3 --csv /tmp/race/noise.csv
   ```

3. Race the old header against the new one:

   ```
   python3 utilities/horse_race_queue_improvements.py --a /tmp/race/old-benchmark --b /tmp/race/new-benchmark --cores 2,3 --noise /tmp/race/noise.csv
   ```

`--cores` takes the consumer core and the producer core. Use two isolated cores that share an L3 cache. Each race takes a minute or two. `--help` lists the other options, such as `--cases` to choose the tests.

### How to read the result

| Column | Meaning |
|---|---|
| `case` | queue / storage / test / slots / message size in bytes |
| `A ns`, `B ns` | median time per message, or per round trip, of the old and the new version |
| `B vs A` | above 1 means that the new version is faster, so 1.10 is 10 % faster |
| `95 % interval` | the range in which the real ratio probably lies |
| `noise` | how far apart two builds of the same header were in step 2 |
| `verdict` | `faster` or `slower` only if the interval excludes 1 and the difference is larger than 2 % and than the noise |

If a case is slower, build both versions with the two `-falign` flags and race them again. If the difference is gone, it came from where the compiler put the code and not from your change.
