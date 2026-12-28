// Copyright (c) 2024 Andrew Drogalis
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the “Software”), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.

// Benchmark for dro::SPSCQueue and, where their headers are found, its rivals.
//
//   ./SPSC-Queue-Benchmark 2 3                 consumer core, producer core
//   ./SPSC-Queue-Benchmark 2 3 --roundtrip     also measures round trips
//   ./SPSC-Queue-Benchmark 2 3 --queue=dro --capacity=1024
//   ./SPSC-Queue-Benchmark 2 3 --set=decision  the main cases of dro only
//   ./SPSC-Queue-Benchmark 2 3 --set=full --queue=dro --test=try --message=8,64
//
// utilities/horse_race_queue_improvements.py uses this program to compare two
// versions of the header. See utilities/README.md.

#include <algorithm>   // for equal, max, min, sort
#include <array>       // for array
#include <charconv>    // for from_chars
#include <chrono>      // for steady_clock, duration
#include <cstdint>     // for uint32_t, uint64_t
#include <cstdio>      // for printf, puts, fputs, fflush
#include <cstdlib>     // for _Exit
#include <cstring>     // for memcpy, strerror
#include <fstream>     // for ifstream
#include <latch>       // for latch
#include <map>         // for map
#include <memory>      // for unique_ptr
#include <optional>    // for optional
#include <random>      // for mt19937
#include <string>      // for string, getline, stoul, to_string
#include <thread>      // for thread
#include <type_traits> // for conditional_t
#include <utility>     // for as_const, forward, move
#include <vector>      // for vector

#include <alloca.h>  // for alloca
#include <pthread.h> // for pthread_setaffinity_np, pthread_getaffinity_np
#include <sched.h>   // for cpu_set_t, CPU_SET, CPU_EQUAL, sched_getcpu
#include <signal.h>  // for signal, SIGALRM
#include <unistd.h>  // for alarm, write, _exit

// ----------------------------------------------------------------- Adapters
// Every queue has try_push(value), try_pop(value) and capacity(). If it also
// has push(value) and pop(value), they must block; else try_ is retried.

#include "dro/spsc-queue.hpp"
template <typename T, std::size_t N = 0> struct Dro : dro::SPSCQueue<T, N> {
  explicit Dro(std::size_t capacity)
    requires(N == 0)
      : dro::SPSCQueue<T, N>(capacity) {}
  explicit Dro(std::size_t /* is N */)
    requires(N > 0)
  {}
};
template <typename T> using DroHeap = Dro<T>;
template <typename T> using DroStack8 = Dro<T, 8>;
template <typename T> using DroStack64 = Dro<T, 64>;
template <typename T> using DroStack1024 = Dro<T, 1024>;

#if __has_include(<rigtorp/SPSCQueue.h>)
#include <rigtorp/SPSCQueue.h>
template <typename T> struct Rigtorp : rigtorp::SPSCQueue<T> {
  using rigtorp::SPSCQueue<T>::SPSCQueue;
  bool try_pop(T &value) {
    T *front = this->front();
    if (front) {
      value = std::move(*front);
      rigtorp::SPSCQueue<T>::pop();
    }
    return front;
  }
};
#endif

#if __has_include(<readerwriterqueue/readerwriterqueue.h>)
#include <readerwriterqueue/readerwriterqueue.h>
template <typename T> struct Moodycamel : moodycamel::ReaderWriterQueue<T> {
  using moodycamel::ReaderWriterQueue<T>::ReaderWriterQueue;
  bool try_push(const T &value) { return this->try_enqueue(value); }
  bool try_pop(T &value) { return this->try_dequeue(value); }
  std::size_t capacity() const { return this->max_capacity(); } // rounded up
};
#endif

#if __has_include(<boost/lockfree/spsc_queue.hpp>)
#include <boost/lockfree/spsc_queue.hpp>
template <typename T> struct Boost {
  boost::lockfree::spsc_queue<T> queue; // its own push and pop do not block
  explicit Boost(std::size_t capacity) : queue(capacity) {}
  bool try_push(const T &value) { return queue.push(value); }
  bool try_pop(T &value) { return queue.pop(value); }
  std::size_t capacity() const { return queue.write_available(); }
};
#endif

#if __has_include(<folly/ProducerConsumerQueue.h>)
#include <folly/ProducerConsumerQueue.h>
template <typename T> struct Folly : folly::ProducerConsumerQueue<T> {
  explicit Folly(std::size_t capacity) // a queue of size n holds n - 1
      : folly::ProducerConsumerQueue<T>(
            static_cast<std::uint32_t>(capacity + 1)) {}
  bool try_push(const T &value) { return this->write(value); }
  bool try_pop(T &value) { return this->read(value); }
};
#endif

namespace {

// ----------------------------------------------------------------- Messages
// make(i) builds message i, differs(value, i) is nonzero if a popped value is
// not message i. Both go through every byte.

template <std::size_t Bytes> struct Number {
  using Word = std::conditional_t<(Bytes < 8), std::uint32_t, std::uint64_t>;
  using Type = std::array<Word, Bytes / sizeof(Word)>;
  static constexpr std::size_t bytes = Bytes;
  static std::string name() { return std::to_string(Bytes); }
  static Type make(std::size_t i) {
    Type words;
    words.fill(static_cast<Word>(i));
    return words;
  }
  static Word differs(const Type &words, std::size_t i) {
    Word difference{};
    for (const Word word : words) {
      difference |= word ^ static_cast<Word>(i);
    }
    return difference;
  }
};

struct Text { // 48 characters, so every copy allocates
  using Type = std::string;
  static constexpr std::size_t bytes = sizeof(Type) + 64;
  static std::string name() { return "string"; }
  static const Type &make(std::size_t i) {
    thread_local Type text(48, ' ');
    const auto words = Number<48>::make(i);
    std::memcpy(text.data(), words.data(), text.size());
    return text;
  }
  static bool differs(const Type &text, std::size_t i) {
    return text != make(i);
  }
};

// ------------------------------------------------------------------ Harness

using Clock = std::chrono::steady_clock;
constexpr double kTargetNs = 40e6; // length of one measurement
std::vector<int> cores;            // of the consumer and the producer

[[noreturn]] void fail(const std::string &message) {
  std::fflush(stdout);
  std::fputs((message + '\n').c_str(), stderr);
  std::_Exit(1);
}

void pin(int core) {
  cpu_set_t wanted, actual;
  CPU_ZERO(&wanted);
  CPU_SET(static_cast<std::size_t>(core), &wanted);
  // These functions return the error number, they do not set errno
  int error = pthread_setaffinity_np(pthread_self(), sizeof wanted, &wanted);
  if (!error) {
    error = pthread_getaffinity_np(pthread_self(), sizeof actual, &actual);
  }
  if (error || !CPU_EQUAL(&wanted, &actual) || sched_getcpu() != core) {
    fail("error: cannot pin a thread to core " + std::to_string(core) + ": " +
         (error ? std::strerror(error) : "it runs somewhere else"));
  }
}

enum class Test { Blocking, Try, RoundTrip };

template <Test test> void push(auto &queue, auto &&value) {
  if constexpr (test != Test::Try && requires { queue.push(value); }) {
    queue.push(std::forward<decltype(value)>(value));
  } else {
    while (!queue.try_push(std::forward<decltype(value)>(value))) {
    }
  }
}

template <Test test> void pop(auto &queue, auto &value) {
  if constexpr (test != Test::Try && requires { queue.pop(value); }) {
    queue.pop(value);
  } else {
    while (!queue.try_pop(value)) {
    }
  }
}

// Consumes the messages [first, last) and checks them. In the round trip it
// first asks for each of them. Not inlined, so that the warm-up runs the same
// machine code as the measurement.
template <typename Message, Test test, typename Queue>
[[gnu::noinline]] void consume(Queue &queue, std::optional<Queue> &requests,
                               std::size_t first, std::size_t last) {
  typename Message::Type value{};
  std::uint64_t difference{};
  for (std::size_t i = first; i != last; ++i) {
    if constexpr (test == Test::RoundTrip) {
      push<test>(*requests, Message::make(i));
    }
    pop<test>(queue, value);
    difference |= Message::differs(value, i);
  }
  if (difference) {
    fail("error: messages were lost, damaged or out of order");
  }
}

// Produces the messages [first, last), or in the round trip sends back what it
// was sent.
template <typename Message, Test test, typename Queue>
[[gnu::noinline]] void produce(Queue &queue, std::optional<Queue> &requests,
                               std::size_t first, std::size_t last) {
  [[maybe_unused]] typename Message::Type value{};
  for (std::size_t i = first; i != last; ++i) {
    if constexpr (test == Test::RoundTrip) {
      pop<test>(*requests, value);
      push<test>(queue, std::as_const(value));
    } else {
      push<test>(queue, Message::make(i));
    }
  }
}

// Returns the nanoseconds that the consumer needs for `count` messages, after a
// warm-up. The queue starts half full: in huge queues the speed depends on how
// far the consumer is behind the producer, and that would otherwise be chance.
template <typename Message, Test test, typename Queue>
double measure(Queue &queue, std::optional<Queue> &requests,
               std::size_t count) {
  const std::size_t lap = queue.capacity() + 1;
  const std::size_t half = test == Test::RoundTrip ? 0 : queue.capacity() / 2;
  const std::size_t begin = std::clamp<std::size_t>(2 * lap, 10'000, 100'000);
  const std::size_t end = begin + count;
  // One more lap keeps the producer busy until the clock has stopped
  const std::size_t total = test == Test::RoundTrip ? end : end + lap;
  std::chrono::duration<double, std::nano> elapsed{};
  std::latch start{2};

  produce<Message, test>(queue, requests, 0, half);
  std::thread consumer([&] {
    pin(cores[0]);
    start.arrive_and_wait();
    consume<Message, test>(queue, requests, 0, begin);
    const auto startTime = Clock::now();
    consume<Message, test>(queue, requests, begin, end);
    elapsed = Clock::now() - startTime;
    consume<Message, test>(queue, requests, end, total);
  });
  start.arrive_and_wait();
  produce<Message, test>(queue, requests, half, total);
  consumer.join();
  return elapsed.count();
}

// Fills the queue and empties it, so that no page fault is timed.
template <typename Message, typename Queue> void touch(Queue &queue) {
  const std::size_t capacity = queue.capacity();
  for (std::size_t i{}; i != capacity; ++i) {
    if (!queue.try_push(Message::make(i))) {
      fail("error: a queue holds less than its capacity");
    }
  }
  std::optional<Queue> none;
  consume<Message, Test::Try>(queue, none, 0, capacity);
}

struct Case {
  std::size_t capacity;
  std::size_t holds{}; // the real capacity
  std::size_t count{}; // messages to time, chosen by the first measurement
};

// Returns nanoseconds per message or per round trip.
template <typename Queue, typename Message, Test test> double run(Case &c) {
  Queue queue(c.capacity);
  std::optional<Queue> requests;
  touch<Message>(queue);
  if constexpr (test == Test::RoundTrip) {
    touch<Message>(requests.emplace(c.capacity));
  }
  c.holds = queue.capacity();
  if (!c.count) {
    double ns{};
    for (c.count = 5'000; ns < kTargetNs / 8;) {
      ns = measure<Message, test>(queue, requests, c.count);
      c.count = static_cast<std::size_t>(static_cast<double>(c.count) *
                                         std::min(kTargetNs / ns, 20.));
    }
  }
  return measure<Message, test>(queue, requests, c.count) /
         static_cast<double>(c.count);
}

// The position of a queue within a page can change its speed by 20 % and more,
// and address randomisation picks another one in each process. So every
// measurement moves the stack and the heap, in the steps that alignas(64) and
// malloc allow. The seed alone decides how far, so two programs with the same
// seed get the same positions.
double runPlaced(double (*run)(Case &), Case &c, std::mt19937 &random) {
  // The small gap moves small queues. The other one is too large for the holes
  // in the heap and moves large queues. Freed late, or malloc would reuse them.
  static std::array<std::unique_ptr<char[]>, 16> gaps;
  static std::size_t next{};
  for (const std::size_t size : {0ul, 100'000ul}) {
    gaps[next++ % gaps.size()].reset(new char[size + 16 * (random() % 256)]);
  }
  alignas(4096) std::array<char, 4096> page;
  auto *shift = static_cast<char *>(alloca(64 * (random() % 64) + 1));
  asm volatile("" : : "r"(page.data()), "r"(shift) : "memory"); // keep both
  return run(c);
}

// ------------------------------------------------------------- Command line

const char *const kUsage =
    "usage: SPSC-Queue-Benchmark CONSUMER_CORE PRODUCER_CORE [options]\n"
    "  --set=default (every queue), decision (the main cases of dro) or full\n"
    "  --roundtrip (adds the round trips to the default set)\n"
    "  --queue=  --storage=  --test=  --capacity=  --message=   as in 8,64\n"
    "  --reps=3  --seed=1  --timeout=30 (seconds)  --csv  --list";

using Parts = std::array<std::string, 5>; // of the name of a case
const Parts kFilters{"--queue", "--storage", "--test", "--capacity",
                     "--message"};
std::map<std::string, std::string> options{
    {"--set", "default"}, {"--queue", "*"},    {"--storage", "*"},
    {"--test", "*"},      {"--capacity", "*"}, {"--message", "*"},
    {"--reps", "3"},      {"--seed", "1"},     {"--timeout", "30"},
    {"--csv", ""},        {"--list", ""},      {"--roundtrip", ""}};

int number(const std::string &text, int least) {
  int value{-1};
  const char *const end = text.data() + text.size();
  if (std::from_chars(text.data(), end, value).ptr != end || value < least) {
    fail(kUsage);
  }
  return value;
}

void parse(int argc, char *argv[]) {
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    const std::string key = argument.substr(0, argument.find('='));
    if (options.contains(key)) {
      options[key] = key == argument ? "yes" : argument.substr(key.size() + 1);
    } else {
      cores.push_back(number(argument, 0));
    }
  }
  const std::string &set = options["--set"];
  if ((set != "default" && set != "decision" && set != "full") ||
      (options["--list"].empty() &&
       (cores.size() != 2 || cores[0] == cores[1]))) {
    fail(kUsage);
  }
}

bool contains(const std::string &list, const std::string &value) {
  return list == "*" ||
         (',' + list + ',').find(',' + value + ',') != std::string::npos;
}

// The default set leaves the round trips out, unless they are asked for.
bool withRoundTrips() {
  const std::string &test = options["--test"];
  return test == "*"
             ? options["--set"] != "default" || !options["--roundtrip"].empty()
             : contains(test, "roundtrip");
}

bool selected(const Parts &p) {
  for (std::size_t i{}; i != p.size(); ++i) {
    if (!contains(options[kFilters[i]], p[i])) {
      return false;
    }
  }
  const std::string &set = options["--set"];
  if (set == "full") {
    return true;
  }
  const bool blocking = p[2] == "blocking";
  if (p[1] != "heap" ||
      !(blocking || (p[2] == "roundtrip" && withRoundTrips()))) {
    return false;
  }
  if (set == "decision") {
    return p[0] == "dro" &&
           contains(blocking ? "8,64,1024,65536" : "1024", p[3]) &&
           contains(blocking ? "8,64" : "8", p[4]);
  }
  return p[4] != "string" &&
         contains(blocking ? "8,64,1024,65536,1048576,10000000"
                           : "1024,1048576,10000000",
                  p[3]);
}

// ------------------------------------------------------------------- Output

// Returns the first line that starts with `prefix`, without it.
std::string readLine(const std::string &path, const std::string &prefix = "") {
  std::ifstream file(path);
  std::string line;
  while (std::getline(file, line) && !line.starts_with(prefix)) {
  }
  return line.empty() ? "unknown" : line.substr(prefix.size());
}

void printEnvironment() {
  const std::string compiler = __VERSION__; // GCC only gives the number
  const std::string cpus = "/sys/devices/system/cpu/";
  const auto print = [](const std::string &name, const std::string &value) {
    std::printf("# %s: %s\n", name.c_str(), value.c_str());
  };
  print("compiler", (compiler[0] <= '9' ? "GCC " : "") + compiler);
#ifndef __OPTIMIZE__
  print("WARNING", "built without optimisation, the results mean nothing");
#endif
  print("cpu", readLine("/proc/cpuinfo", "model name\t: "));
  print("isolated cores", readLine(cpus + "isolated"));
  for (const int core : cores) {
    const std::string name = "cpu" + std::to_string(core);
    print((core == cores[0] ? "consumer: " : "producer: ") + name +
              ", governor",
          readLine(cpus + name + "/cpufreq/scaling_governor"));
  }
  print("load average", readLine("/proc/loadavg"));
}

std::string stuckMessage; // also shows that at least one case was selected

void onTimeout(int) { // only async-signal-safe calls are allowed here
  if (write(STDERR_FILENO, stuckMessage.data(), stuckMessage.size())) {
  }
  _exit(1);
}

void printHeader() {
  if (!options["--csv"].empty()) {
    std::puts("case,rep,holds,messages,ns");
    return;
  }
  std::printf(
      "# ns/message and million/s: median of %s runs%s\n"
      "# spread: how much slower the slowest run was than the fastest\n\n"
      "%-10s  %-7s  %-9s  %9s  %6s  %10s  %9s  %7s\n",
      options["--reps"].c_str(),
      withRoundTrips() ? ", per round trip in the roundtrip test" : "", "queue",
      "storage", "test", "slots", "bytes", "ns/message", "million/s", "spread");
}

void printRow(const Parts &p, const Case &c, std::vector<double> ns) {
  static Parts last;
  if (!std::equal(p.begin(), p.end() - 1, last.begin())) {
    std::puts(""); // between groups that only differ in the message size
  }
  last = p;
  std::sort(ns.begin(), ns.end());
  const double median = (ns[(ns.size() - 1) / 2] + ns[ns.size() / 2]) / 2;
  std::printf("%-10s  %-7s  %-9s  %9s  %6s  %10.2f  %9.2f  %6.1f%%",
              p[0].c_str(), p[1].c_str(), p[2].c_str(), p[3].c_str(),
              p[4].c_str(), median, 1'000 / median,
              100 * (ns.back() / ns.front() - 1));
  if (c.holds != c.capacity) {
    std::printf("  has %zu slots", c.holds);
  }
  std::puts("");
}

// Lists or measures one case, if it is selected and its queues fit into memory.
void runCase(const Parts &p, std::size_t bytes, double (*run)(Case &)) {
  if (!selected(p)) {
    return;
  }
  const std::string name =
      p[0] + '/' + p[1] + '/' + p[2] + '/' + p[3] + '/' + p[4];
  stuckMessage = "error: " + name + " is stuck\n";
  if (!options["--list"].empty()) {
    std::puts(name.c_str());
    return;
  }
  static const std::size_t memory =
      1024 * std::stoul(readLine("/proc/meminfo", "MemTotal:"));
  if (bytes > memory / 2) {
    std::printf("# skipped %s, it needs %zu MB\n", name.c_str(),
                bytes / 1'000'000);
    return;
  }
  Case c{std::stoul(p[3])};
  std::mt19937 random(static_cast<unsigned>(number(options["--seed"], 0)));
  std::vector<double> ns;
  for (int rep = 0; rep != number(options["--reps"], 1); ++rep) {
    alarm(static_cast<unsigned>(number(options["--timeout"], 1)));
    ns.push_back(runPlaced(run, c, random));
    alarm(0);
    if (!options["--csv"].empty()) {
      std::printf("%s,%d,%zu,%zu,%.4f\n", name.c_str(), rep, c.holds, c.count,
                  ns.back());
    }
  }
  if (options["--csv"].empty()) {
    printRow(p, c, ns);
  }
  std::fflush(stdout);
}

// ------------------------------------------------------------ List of cases

template <typename... Message> struct Messages {};
constexpr Messages<Number<4>, Number<8>, Number<16>, Number<32>, Number<64>,
                   Number<128>, Number<256>, Text>
    kMessages;

template <template <typename> class Queue, Test test, typename... Message>
void runTest(Messages<Message...>, const Parts &names,
             const std::vector<std::size_t> &capacities) {
  for (const std::size_t capacity : capacities) {
    const std::size_t slots = capacity * (test == Test::RoundTrip ? 2 : 1);
    (runCase({names[0], names[1], names[2], std::to_string(capacity),
              Message::name()},
             slots * Message::bytes,
             run<Queue<typename Message::Type>, Message, test>),
     ...);
  }
}

template <template <typename> class Queue>
void runQueue(const char *queue, const char *storage,
              const std::vector<std::size_t> &capacities) {
  runTest<Queue, Test::Blocking>(kMessages, {queue, storage, "blocking"},
                                 capacities);
  runTest<Queue, Test::Try>(kMessages, {queue, storage, "try"}, capacities);
  runTest<Queue, Test::RoundTrip>(kMessages, {queue, storage, "roundtrip"},
                                  capacities);
}

} // namespace

int main(int argc, char *argv[]) {
  parse(argc, argv);
  if (options["--list"].empty()) {
    signal(SIGALRM, onTimeout);
    pin(cores[1]);
    printEnvironment();
    printHeader();
  }
  const std::vector<std::size_t> heap{2,     4,      8,         16,        64,
                                      1'024, 65'536, 1'048'576, 10'000'000};
  runQueue<DroHeap>("dro", "heap", heap);
  runQueue<DroStack8>("dro", "stack", {8});
  runQueue<DroStack64>("dro", "stack", {64});
  runQueue<DroStack1024>("dro", "stack", {1'024});
#if __has_include(<rigtorp/SPSCQueue.h>)
  runQueue<Rigtorp>("rigtorp", "heap", heap);
#endif
#if __has_include(<readerwriterqueue/readerwriterqueue.h>)
  runQueue<Moodycamel>("moodycamel", "heap", heap);
#endif
#if __has_include(<boost/lockfree/spsc_queue.hpp>)
  runQueue<Boost>("boost", "heap", heap);
#endif
#if __has_include(<folly/ProducerConsumerQueue.h>)
  runQueue<Folly>("folly", "heap", heap);
#endif
  if (stuckMessage.empty()) {
    fail("error: no such case, try --list --set=full");
  }
}
