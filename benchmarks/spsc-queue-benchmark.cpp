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
// The time per message includes writing and checking every byte of it.
//
// utilities/horse_race_queue_improvements.py uses this program to compare two
// versions of the header. See utilities/README.md.

#include <algorithm>   // for clamp, min, sort
#include <array>       // for array
#include <barrier>     // for barrier
#include <charconv>    // for from_chars
#include <chrono>      // for steady_clock, duration
#include <cstdint>     // for uint32_t, uint64_t
#include <cstdio>      // for printf, snprintf, puts, fputs, fflush
#include <cstdlib>     // for _Exit
#include <cstring>     // for memcpy, strerror, strlen
#include <fstream>     // for ifstream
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

// ----------------------------------------------------------- Queue adapters
// Every queue has try_push(value), try_pop(value) and capacity(). If it also
// has push(value) and pop(value), they must block; else try_ is retried.

#include "dro/spsc-queue.hpp"
template <typename T, std::size_t StackCapacity = 0>
struct DroQueue : dro::SPSCQueue<T, StackCapacity> {
  explicit DroQueue(std::size_t capacity)
    requires(StackCapacity == 0)
      : dro::SPSCQueue<T, StackCapacity>(capacity) {}
  explicit DroQueue(std::size_t /* is StackCapacity */)
    requires(StackCapacity > 0)
  {}
};
template <typename T> using DroHeapQueue = DroQueue<T>;
template <typename T> using DroStackQueue8 = DroQueue<T, 8>;
template <typename T> using DroStackQueue64 = DroQueue<T, 64>;
template <typename T> using DroStackQueue1024 = DroQueue<T, 1024>;

#if __has_include(<rigtorp/SPSCQueue.h>)
#include <rigtorp/SPSCQueue.h>
template <typename T> struct RigtorpQueue : rigtorp::SPSCQueue<T> {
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
template <typename T>
struct MoodycamelQueue : moodycamel::ReaderWriterQueue<T> {
  using moodycamel::ReaderWriterQueue<T>::ReaderWriterQueue;
  bool try_push(const T &value) { return this->try_enqueue(value); }
  bool try_pop(T &value) { return this->try_dequeue(value); }
  std::size_t capacity() const { return this->max_capacity(); } // rounded up
};
#endif

#if __has_include(<boost/lockfree/spsc_queue.hpp>)
#include <boost/lockfree/spsc_queue.hpp>
template <typename T> struct BoostQueue {
  boost::lockfree::spsc_queue<T> queue; // its own push and pop do not block
  explicit BoostQueue(std::size_t capacity) : queue(capacity) {}
  bool try_push(const T &value) { return queue.push(value); }
  bool try_pop(T &value) { return queue.pop(value); }
  std::size_t capacity() const { return queue.write_available(); }
};
#endif

#if __has_include(<folly/ProducerConsumerQueue.h>)
#include <folly/ProducerConsumerQueue.h>
template <typename T> struct FollyQueue : folly::ProducerConsumerQueue<T> {
  using Base = folly::ProducerConsumerQueue<T>;
  // In older versions of Folly a queue of size n only holds n - 1 messages
  explicit FollyQueue(std::size_t capacity)
      : Base(static_cast<std::uint32_t>(capacity + 2 - Base(2).capacity())) {}
  bool try_push(const T &value) { return this->write(value); }
  bool try_pop(T &value) { return this->read(value); }
};
#endif

namespace {

// ------------------------------------------------------------ Message types
// createMessage(index) builds the message with that number. findDifference()
// returns nonzero if a popped message is not the one with the expected number.
// Both go through every byte.

template <std::size_t MessageBytes> struct NumberMessage {
  using Word =
      std::conditional_t<(MessageBytes < 8), std::uint32_t, std::uint64_t>;
  using Type = std::array<Word, MessageBytes / sizeof(Word)>;
  static constexpr std::size_t kBytesPerSlot = MessageBytes;
  static std::string name() { return std::to_string(MessageBytes); }
  static Type createMessage(std::size_t messageIndex) {
    Type words;
    words.fill(static_cast<Word>(messageIndex));
    return words;
  }
  static Word findDifference(const Type &words, std::size_t expectedIndex) {
    Word differentBits{};
    for (const Word word : words) {
      differentBits |= word ^ static_cast<Word>(expectedIndex);
    }
    return differentBits;
  }
};

struct StringMessage { // 48 characters, so every copy allocates
  using Type = std::string;
  static constexpr std::size_t kBytesPerSlot = sizeof(Type) + 64;
  static std::string name() { return "string"; }
  static const Type &createMessage(std::size_t messageIndex) {
    thread_local Type text(48, ' ');
    const auto words = NumberMessage<48>::createMessage(messageIndex);
    std::memcpy(text.data(), words.data(), text.size());
    return text;
  }
  static bool findDifference(const Type &text, std::size_t expectedIndex) {
    return text != createMessage(expectedIndex);
  }
};

// -------------------------------------------------------------- Measurement

using Clock = std::chrono::steady_clock;
constexpr double kTargetMeasurementNanoseconds = 40e6;
int consumerCore{-1};
int producerCore{-1};

[[noreturn]] void exitWithError(const std::string &message) {
  std::fflush(stdout);
  std::fputs((message + '\n').c_str(), stderr);
  std::_Exit(1);
}

void pinCurrentThreadToCore(int core) {
  cpu_set_t wantedCores, actualCores;
  CPU_ZERO(&wantedCores);
  CPU_SET(static_cast<std::size_t>(core), &wantedCores);
  // These functions return the error number, they do not set errno
  int error =
      pthread_setaffinity_np(pthread_self(), sizeof wantedCores, &wantedCores);
  if (!error) {
    error = pthread_getaffinity_np(pthread_self(), sizeof actualCores,
                                   &actualCores);
  }
  if (error || !CPU_EQUAL(&wantedCores, &actualCores) ||
      sched_getcpu() != core) {
    exitWithError("error: cannot pin a thread to core " + std::to_string(core) +
                  ": " +
                  (error ? std::strerror(error) : "it runs somewhere else"));
  }
}

enum class TestType { Blocking, Try, RoundTrip };

template <TestType testType> void pushUntilAccepted(auto &queue, auto &&value) {
  if constexpr (testType != TestType::Try && requires { queue.push(value); }) {
    queue.push(std::forward<decltype(value)>(value));
  } else {
    while (!queue.try_push(std::forward<decltype(value)>(value))) {
    }
  }
}

template <TestType testType> void popUntilReceived(auto &queue, auto &value) {
  if constexpr (testType != TestType::Try && requires { queue.pop(value); }) {
    queue.pop(value);
  } else {
    while (!queue.try_pop(value)) {
    }
  }
}

// Pops the messages [firstIndex, endIndex) and checks them. In the round trip
// it first asks for each of them. Not inlined, so that the warm-up runs the
// same machine code as the measurement.
template <typename Message, TestType testType, typename Queue>
[[gnu::noinline]] void
consumeMessages(Queue &messageQueue, std::optional<Queue> &requestQueue,
                std::size_t firstIndex, std::size_t endIndex) {
  typename Message::Type message{};
  std::uint64_t difference{};
  for (std::size_t index = firstIndex; index != endIndex; ++index) {
    if constexpr (testType == TestType::RoundTrip) {
      pushUntilAccepted<testType>(*requestQueue, Message::createMessage(index));
    }
    popUntilReceived<testType>(messageQueue, message);
    difference |= Message::findDifference(message, index);
  }
  if (difference) {
    exitWithError("error: messages were lost, damaged or out of order");
  }
}

// Pushes the messages [firstIndex, endIndex). In the round trip it sends back
// each request instead.
template <typename Message, TestType testType, typename Queue>
[[gnu::noinline]] void
produceMessages(Queue &messageQueue, std::optional<Queue> &requestQueue,
                std::size_t firstIndex, std::size_t endIndex) {
  [[maybe_unused]] typename Message::Type request{};
  for (std::size_t index = firstIndex; index != endIndex; ++index) {
    if constexpr (testType == TestType::RoundTrip) {
      popUntilReceived<testType>(*requestQueue, request);
      pushUntilAccepted<testType>(messageQueue, std::as_const(request));
    } else {
      pushUntilAccepted<testType>(messageQueue, Message::createMessage(index));
    }
  }
}

// Returns the nanoseconds until both threads have processed `timedMessages`
// messages, after a warm-up. The clock covers both, or a slow producer would
// not show while the consumer reads messages that are already in the queue.
//
// The producer starts half a queue ahead: in huge queues the speed depends on
// how far the consumer is behind, and that would otherwise be chance.
template <typename Message, TestType testType, typename Queue>
double measureNanoseconds(Queue &messageQueue,
                          std::optional<Queue> &requestQueue,
                          std::size_t timedMessages) {
  const std::size_t messagesAhead =
      testType == TestType::RoundTrip ? 0 : messageQueue.capacity() / 2;
  const std::size_t warmUpEnd =
      std::clamp<std::size_t>(2 * messageQueue.capacity(), 10'000, 100'000);
  const std::size_t timedEnd = warmUpEnd + timedMessages;

  const auto consume = [&](std::size_t firstIndex, std::size_t endIndex) {
    consumeMessages<Message, testType>(messageQueue, requestQueue, firstIndex,
                                       endIndex);
  };
  const auto produce = [&](std::size_t firstIndex, std::size_t endIndex) {
    produceMessages<Message, testType>(messageQueue, requestQueue, firstIndex,
                                       endIndex);
  };
  // Each function runs once, when the second thread has arrived
  Clock::time_point startTime, stopTime;
  std::barrier bothWarmedUp{2, [&]() noexcept { startTime = Clock::now(); }};
  std::barrier bothFinished{2, [&]() noexcept { stopTime = Clock::now(); }};

  produce(0, messagesAhead);
  std::thread consumer([&] {
    pinCurrentThreadToCore(consumerCore);
    consume(0, warmUpEnd);
    bothWarmedUp.arrive_and_wait();
    consume(warmUpEnd, timedEnd);
    bothFinished.arrive_and_wait();
    consume(timedEnd, timedEnd + messagesAhead); // empties the queue
  });
  produce(messagesAhead, messagesAhead + warmUpEnd);
  bothWarmedUp.arrive_and_wait();
  produce(messagesAhead + warmUpEnd, messagesAhead + timedEnd);
  bothFinished.arrive_and_wait();
  consumer.join();
  return std::chrono::duration<double, std::nano>(stopTime - startTime).count();
}

// Uses every slot once, so that no page fault is timed.
template <typename Message, typename Queue>
void fillAndEmptyQueue(Queue &queue) {
  const std::size_t capacity = queue.capacity();
  for (std::size_t index{}; index != capacity; ++index) {
    if (!queue.try_push(Message::createMessage(index))) {
      exitWithError("error: a queue holds less than its capacity");
    }
  }
  std::optional<Queue> noRequestQueue;
  consumeMessages<Message, TestType::Try>(queue, noRequestQueue, 0, capacity);
}

struct BenchmarkCase {
  std::size_t requestedCapacity;
  std::size_t actualCapacity{};
  std::size_t timedMessages{}; // chosen by the first repetition
};

// Creates new queues and returns nanoseconds per message or per round trip.
template <typename Queue, typename Message, TestType testType>
double runRepetition(BenchmarkCase &benchmarkCase) {
  Queue messageQueue(benchmarkCase.requestedCapacity);
  std::optional<Queue> requestQueue;
  fillAndEmptyQueue<Message>(messageQueue);
  if constexpr (testType == TestType::RoundTrip) {
    fillAndEmptyQueue<Message>(
        requestQueue.emplace(benchmarkCase.requestedCapacity));
  }
  benchmarkCase.actualCapacity = messageQueue.capacity();

  std::size_t &timedMessages = benchmarkCase.timedMessages;
  if (timedMessages == 0) {
    timedMessages = 5'000;
    double nanoseconds{};
    while (nanoseconds < kTargetMeasurementNanoseconds / 8) {
      nanoseconds = measureNanoseconds<Message, testType>(
          messageQueue, requestQueue, timedMessages);
      const double growth =
          std::min(kTargetMeasurementNanoseconds / nanoseconds, 20.);
      timedMessages =
          static_cast<std::size_t>(static_cast<double>(timedMessages) * growth);
    }
  }
  return measureNanoseconds<Message, testType>(messageQueue, requestQueue,
                                               timedMessages) /
         static_cast<double>(timedMessages);
}
using RepetitionFunction = double (*)(BenchmarkCase &);

// The position of a queue within a page can change its speed by 20 % and more,
// and address randomisation picks another one in each process. So every
// repetition moves the stack and the heap, in the steps that alignas(64) and
// malloc allow. The seed alone decides how far, so two programs with the same
// seed get the same positions. Queues above 32 MB always start at the same
// place in a page, because malloc maps them separately.
double runRepetitionAtRandomPosition(RepetitionFunction runRepetition,
                                     BenchmarkCase &benchmarkCase,
                                     std::mt19937 &randomNumbers) {
  // The small gap moves small queues. The other one is too large for the holes
  // in the heap and moves large queues. Freed late, or malloc would reuse them.
  static std::array<std::unique_ptr<char[]>, 16> heapGaps;
  static std::size_t nextHeapGap{};
  for (const std::size_t minimumGapBytes : {0ul, 100'000ul}) {
    heapGaps[nextHeapGap++ % heapGaps.size()].reset(
        new char[minimumGapBytes + 16 * (randomNumbers() % 256)]);
  }
  alignas(4096) std::array<char, 4096> stackPage;
  auto *stackGap = static_cast<char *>(alloca(64 * (randomNumbers() % 64) + 1));
  // Keeps the compiler from removing them
  asm volatile("" : : "r"(stackPage.data()), "r"(stackGap) : "memory");
  return runRepetition(benchmarkCase);
}

// ------------------------------------------------------------- Command line

const char *const kUsage =
    "usage: SPSC-Queue-Benchmark CONSUMER_CORE PRODUCER_CORE [options]\n"
    "  --set=default (every queue), decision (the main cases of dro) or full\n"
    "  --roundtrip (adds the round trips to the default set)\n"
    "  --queue=  --storage=  --test=  --capacity=  --message=   as in 8,64\n"
    "  --reps=3  --seed=1  --timeout=30 (seconds)  --csv  --list";

std::map<std::string, std::string> optionValues{
    {"--set", "default"}, {"--queue", "*"},    {"--storage", "*"},
    {"--test", "*"},      {"--capacity", "*"}, {"--message", "*"},
    {"--reps", "3"},      {"--seed", "1"},     {"--timeout", "30"},
    {"--csv", ""},        {"--list", ""},      {"--roundtrip", ""}};

bool isOptionGiven(const std::string &option) { // --csv, --list, --roundtrip
  return !optionValues[option].empty();
}

int parseInteger(const std::string &text, int minimum) {
  int value{-1};
  const char *const textEnd = text.data() + text.size();
  if (std::from_chars(text.data(), textEnd, value).ptr != textEnd ||
      value < minimum) {
    exitWithError(kUsage);
  }
  return value;
}

void parseArguments(int argc, char *argv[]) {
  std::vector<int> cores;
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    const std::string option = argument.substr(0, argument.find('='));
    if (optionValues.contains(option)) {
      optionValues[option] =
          option == argument ? "yes" : argument.substr(option.size() + 1);
    } else {
      cores.push_back(parseInteger(argument, 0));
    }
  }
  const std::string &set = optionValues["--set"];
  if (set != "default" && set != "decision" && set != "full") {
    exitWithError(kUsage);
  }
  if (isOptionGiven("--list")) {
    return; // measures nothing, so it needs no cores
  }
  if (cores.size() != 2 || cores[0] == cores[1]) {
    exitWithError(kUsage);
  }
  consumerCore = cores[0];
  producerCore = cores[1];
}

// ------------------------------------------------------- Selection of cases

struct CaseName {
  std::string queue, storage, test, capacity, message;
  std::string withoutMessage() const {
    return queue + '/' + storage + '/' + test + '/' + capacity;
  }
  std::string full() const { return withoutMessage() + '/' + message; }
};

// `list` is separated by commas, "*" contains everything.
bool listContains(const std::string &list, const std::string &value) {
  return list == "*" ||
         (',' + list + ',').find(',' + value + ',') != std::string::npos;
}

// The default set leaves the round trips out, unless they are asked for.
bool areRoundTripsSelected() {
  const std::string &tests = optionValues["--test"];
  if (tests == "*") {
    return optionValues["--set"] != "default" || isOptionGiven("--roundtrip");
  }
  return listContains(tests, "roundtrip");
}

bool isInDecisionSet(const CaseName &name) {
  const bool isBlocking = name.test == "blocking";
  return name.queue == "dro" &&
         listContains(isBlocking ? "8,64,1024,65536" : "1024", name.capacity) &&
         listContains(isBlocking ? "8,64" : "8", name.message);
}

bool isInDefaultSet(const CaseName &name) {
  return name.message != "string" &&
         listContains(name.test == "blocking"
                          ? "8,64,1024,65536,1048576,10000000"
                          : "1024,1048576,10000000",
                      name.capacity);
}

bool isCaseSelected(const CaseName &name) {
  if (!listContains(optionValues["--queue"], name.queue) ||
      !listContains(optionValues["--storage"], name.storage) ||
      !listContains(optionValues["--test"], name.test) ||
      !listContains(optionValues["--capacity"], name.capacity) ||
      !listContains(optionValues["--message"], name.message)) {
    return false;
  }
  const std::string &set = optionValues["--set"];
  if (set == "full") {
    return true;
  }
  if (name.storage != "heap" || name.test == "try" ||
      (name.test == "roundtrip" && !areRoundTripsSelected())) {
    return false;
  }
  return set == "decision" ? isInDecisionSet(name) : isInDefaultSet(name);
}

// ------------------------------------------------------------------- Output

// Returns the rest of the first line that starts with `linePrefix`.
std::string readLineFromFile(const std::string &path,
                             const std::string &linePrefix = "") {
  std::ifstream file(path);
  std::string line;
  while (std::getline(file, line) && !line.starts_with(linePrefix)) {
  }
  return line.empty() ? "unknown" : line.substr(linePrefix.size());
}

void printEnvironment() {
  const std::string compilerVersion = __VERSION__; // GCC only gives the number
  const bool isGcc = compilerVersion[0] <= '9';
  const std::string cpuFolder = "/sys/devices/system/cpu/";
  const auto printSetting = [](const std::string &name,
                               const std::string &value) {
    std::printf("# %s: %s\n", name.c_str(), value.c_str());
  };
  const auto printCore = [&](const std::string &threadName, int core) {
    const std::string coreName = "cpu" + std::to_string(core);
    printSetting(
        threadName + ": " + coreName + ", governor",
        readLineFromFile(cpuFolder + coreName + "/cpufreq/scaling_governor"));
  };
  printSetting("compiler", (isGcc ? "GCC " : "") + compilerVersion);
#ifndef __OPTIMIZE__
  printSetting("WARNING",
               "built without optimisation, the results mean nothing");
#endif
  printSetting("cpu", readLineFromFile("/proc/cpuinfo", "model name\t: "));
  printSetting("isolated cores", readLineFromFile(cpuFolder + "isolated"));
  printCore("consumer", consumerCore);
  printCore("producer", producerCore);
  printSetting("load average", readLineFromFile("/proc/loadavg"));
}

char timeoutMessage[128]; // built in advance for the signal handler

void exitOnTimeout(int) { // only async-signal-safe calls are allowed here
  if (write(STDERR_FILENO, timeoutMessage, std::strlen(timeoutMessage))) {
  }
  _exit(1);
}

void printTableHeader() {
  if (isOptionGiven("--csv")) {
    std::puts("case,rep,holds,messages,ns");
    return;
  }
  std::printf(
      "# ns/message and million/s: median of %s runs%s\n"
      "# spread: how much slower the slowest run was than the fastest\n\n"
      "%-10s  %-7s  %-9s  %9s  %6s  %10s  %9s  %7s\n",
      optionValues["--reps"].c_str(),
      areRoundTripsSelected() ? ", per round trip in the roundtrip test" : "",
      "queue", "storage", "test", "slots", "bytes", "ns/message", "million/s",
      "spread");
}

void printTableRow(const CaseName &name, const BenchmarkCase &benchmarkCase,
                   std::vector<double> nanoseconds) {
  static std::string previousGroup;
  if (name.withoutMessage() != previousGroup) {
    std::puts(""); // between groups that only differ in the message size
  }
  previousGroup = name.withoutMessage();
  std::sort(nanoseconds.begin(), nanoseconds.end());
  const std::size_t count = nanoseconds.size();
  const double median =
      (nanoseconds[(count - 1) / 2] + nanoseconds[count / 2]) / 2;
  const double spread = nanoseconds.back() / nanoseconds.front() - 1;
  std::printf("%-10s  %-7s  %-9s  %9s  %6s  %10.2f  %9.2f  %6.1f%%",
              name.queue.c_str(), name.storage.c_str(), name.test.c_str(),
              name.capacity.c_str(), name.message.c_str(), median,
              1'000 / median, 100 * spread);
  if (benchmarkCase.actualCapacity != benchmarkCase.requestedCapacity) {
    std::printf("  has %zu slots", benchmarkCase.actualCapacity);
  }
  std::puts("");
}

// ------------------------------------------------------------ List of cases

bool wasAnyCaseSelected{false};

// Lists or measures one case, if it is selected and its queues fit into memory.
void runCaseIfSelected(const CaseName &name, std::size_t queueBytes,
                       RepetitionFunction runRepetition) {
  if (!isCaseSelected(name)) {
    return;
  }
  wasAnyCaseSelected = true;
  const std::string fullName = name.full();
  if (isOptionGiven("--list")) {
    std::puts(fullName.c_str());
    return;
  }
  static const std::size_t memoryBytes =
      1024 * std::stoul(readLineFromFile("/proc/meminfo", "MemTotal:"));
  if (queueBytes > memoryBytes / 2) {
    std::printf("# skipped %s, it needs %zu MB\n", fullName.c_str(),
                queueBytes / 1'000'000);
    return;
  }

  std::snprintf(timeoutMessage, sizeof timeoutMessage, "error: %s is stuck\n",
                fullName.c_str());
  const int repetitions = parseInteger(optionValues["--reps"], 1);
  const int timeoutSeconds = parseInteger(optionValues["--timeout"], 1);
  const int seed = parseInteger(optionValues["--seed"], 0);
  std::mt19937 randomNumbers(static_cast<unsigned>(seed));
  BenchmarkCase benchmarkCase{std::stoul(name.capacity)};
  std::vector<double> nanoseconds; // per message, of each repetition
  for (int repetition = 0; repetition != repetitions; ++repetition) {
    alarm(static_cast<unsigned>(timeoutSeconds));
    nanoseconds.push_back(runRepetitionAtRandomPosition(
        runRepetition, benchmarkCase, randomNumbers));
    alarm(0);
    if (isOptionGiven("--csv")) {
      std::printf("%s,%d,%zu,%zu,%.4f\n", fullName.c_str(), repetition,
                  benchmarkCase.actualCapacity, benchmarkCase.timedMessages,
                  nanoseconds.back());
    }
  }
  if (!isOptionGiven("--csv")) {
    printTableRow(name, benchmarkCase, nanoseconds);
  }
  std::fflush(stdout);
}

template <typename... Message> struct MessageTypes {};
constexpr MessageTypes<NumberMessage<4>, NumberMessage<8>, NumberMessage<16>,
                       NumberMessage<32>, NumberMessage<64>, NumberMessage<128>,
                       NumberMessage<256>, StringMessage>
    kAllMessageTypes;

template <template <typename> class Queue, TestType testType,
          typename... Message>
void runTestWithEachMessageType(MessageTypes<Message...>,
                                const std::string &queueName,
                                const std::string &storageName,
                                const std::string &testName,
                                const std::vector<std::size_t> &capacities) {
  constexpr std::size_t numberOfQueues =
      testType == TestType::RoundTrip ? 2 : 1;
  for (const std::size_t capacity : capacities) {
    (runCaseIfSelected(
         {queueName, storageName, testName, std::to_string(capacity),
          Message::name()},
         numberOfQueues * capacity * Message::kBytesPerSlot,
         runRepetition<Queue<typename Message::Type>, Message, testType>),
     ...);
  }
}

template <template <typename> class Queue>
void runAllTests(const std::string &queueName, const std::string &storageName,
                 const std::vector<std::size_t> &capacities) {
  runTestWithEachMessageType<Queue, TestType::Blocking>(
      kAllMessageTypes, queueName, storageName, "blocking", capacities);
  runTestWithEachMessageType<Queue, TestType::Try>(
      kAllMessageTypes, queueName, storageName, "try", capacities);
  runTestWithEachMessageType<Queue, TestType::RoundTrip>(
      kAllMessageTypes, queueName, storageName, "roundtrip", capacities);
}

} // namespace

int main(int argc, char *argv[]) {
  parseArguments(argc, argv);
  if (!isOptionGiven("--list")) {
    signal(SIGALRM, exitOnTimeout);
    pinCurrentThreadToCore(producerCore);
    printEnvironment();
    printTableHeader();
  }
  const std::vector<std::size_t> heapCapacities{
      2, 4, 8, 16, 64, 1'024, 65'536, 1'048'576, 10'000'000};
  runAllTests<DroHeapQueue>("dro", "heap", heapCapacities);
  runAllTests<DroStackQueue8>("dro", "stack", {8});
  runAllTests<DroStackQueue64>("dro", "stack", {64});
  runAllTests<DroStackQueue1024>("dro", "stack", {1'024});
#if __has_include(<rigtorp/SPSCQueue.h>)
  runAllTests<RigtorpQueue>("rigtorp", "heap", heapCapacities);
#endif
#if __has_include(<readerwriterqueue/readerwriterqueue.h>)
  runAllTests<MoodycamelQueue>("moodycamel", "heap", heapCapacities);
#endif
#if __has_include(<boost/lockfree/spsc_queue.hpp>)
  runAllTests<BoostQueue>("boost", "heap", heapCapacities);
#endif
#if __has_include(<folly/ProducerConsumerQueue.h>)
  runAllTests<FollyQueue>("folly", "heap", heapCapacities);
#endif
  if (!wasAnyCaseSelected) {
    exitWithError("error: no such case, try --list --set=full");
  }
}
