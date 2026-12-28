# SPSC Queue

A SPSC lock free queue that pre-allocates all memory and transfers messages to and from the queue using copy/move assignment. Achieves a top performance for all message sizes, even higher than [MoodyCamel ReaderWriterQueue](https://github.com/cameron314/readerwriterqueue)
and [Rigtorp SPSCQueue](https://github.com/rigtorp/SPSCQueue).

## Table of Contents

- [Usage](#Usage)
- [Benchmarks](#Benchmarks)
- [Implementation](#Implementation)
- [Installing](#Installing)
- [Sources](#Sources)
- [License](#License)

## Usage

The queue uses C++20 concepts to overload the read and write operations, by default all reads and writes are moved into and out of
the queue. If the type is non-movable then copy assignment will be used instead.

The full list of template arguments are as follows:

- Type: Must be default constructible and must be copy or move assignable.

- std::size_t: The number of object to allocate on the stack, default is 0.

- Allocator: Allocator to be passed to the vector, takes the type T as the template parameter.

Examples:

```cpp
// Default Heap Allocation
dro::SPSCQueue<T> queue(size);
// Stack Allocation
dro::SPSCQueue<T, size> queue;
// Custom Allocator on the Heap
dro::SPSCQueue<T, 0, Allocator<T>> queue(size, allocator);
```

Note: Stack allocation size hard coded at 2MBs to prevent stack overflow.

#### Constructor

- `explicit SPSCQueue(const std::size_t capacity = 0, const Allocator& allocator = Allocator());`

  Capacity must be a positive number. The default capacity is '0' for a stack allocated queue.

#### Methods

Only one thread may write and only one thread may read at a time. Every method is `noexcept` when the construction and assignment it performs on `T` cannot throw. The overloads that take `const T&` need a copy constructible `T`.

- `void emplace(Args&&... args) noexcept(SPSC_NoThrow_Type<T, Args...>);`

  Constructs type in place, and waits on the reader if the queue is full.

- `void force_emplace(Args&&... args) noexcept(SPSC_NoThrow_Type<T, Args...>);`

  Constructs type in place without checking for space. See [Force methods](#force-methods).

- `[[nodiscard]] bool try_emplace(Args&&... args) noexcept(SPSC_NoThrow_Type<T, Args...>);`

  Returns bool, and constructs type in place. Fails to write if the queue is full.

- `void push(const T& val) noexcept(SPSC_NoThrow_Type<T, const T&>);`

  Waits on the reader if the queue is full.

- `void force_push(const T& val) noexcept(SPSC_NoThrow_Type<T, const T&>);`

  Writes without checking for space. See [Force methods](#force-methods).

- `[[nodiscard]] bool try_push(const T& val) noexcept(SPSC_NoThrow_Type<T, const T&>);`

  Returns bool, and fails to write if the queue is full.

- `void pop(T& val) noexcept(SPSC_NoThrow_Assign<T>);`

  Waits on writer if the queue is empty.

- `[[nodiscard]] bool try_pop(T& val) noexcept(SPSC_NoThrow_Assign<T>);`

  Returns bool, and fails to read if the queue is empty.

- `[[nodiscard]] std::size_t size() const noexcept;`

  Returns the number of elements in the SPSC queue. The reader and the writer can rely on it as a snapshot. When a third thread calls it while the queue is in use, the result can be far off: a nearly empty queue can report nearly full.

- `[[nodiscard]] bool empty() const noexcept;`

  Checks whether the container is empty. The same limits apply as for `size()`.

- `[[nodiscard]] std::size_t capacity() const noexcept;`

  Returns the number of elements that have been allocated.

#### Force methods

`force_emplace` and `force_push` skip the check for a full queue to save time, so correct use is up to the caller:

- Make sure there is space before each call. Writing past the reader races with it and leaves the contents unspecified.
- Do not mix them with `emplace`, `push`, `try_emplace` or `try_push` on the same queue. Those methods can then miss a full queue and overwrite unread elements, even if every forced write had space.

## Benchmarks

These benchmarks were taken on a (4) core Intel(R) Core(TM) i5-9300H CPU @ 2.40GHz with isolcpus on cores 2 and 3.
The linux kernel is v6.10.11-200.fc40.x86_64 and compiled with gcc version 14.2.1.

Most important aspects of benchmarking:

- Have at least two cores isolated with isolcpus enabled in Grub.
- Configure with -DCMAKE_BUILD_TYPE=Release -DSPSC_QUEUE_BUILD_BENCHMARKS=ON
- Pass isolated cores ID number as an executable argument i.e. ./benchmarks/SPSC-Queue-Benchmark 2 3
- Add --roundtrip to also measure the round trip time

These benchmarks are the average of (11) iterations for a heap allocated queue.

<img src="https://raw.githubusercontent.com/drogalis/SPSC-Queue/refs/heads/main/assets/Operations%20per%20Millisecond.png" alt="Operations Per Millisecond Stats" style="padding-top: 10px;">

<img src="https://raw.githubusercontent.com/drogalis/SPSC-Queue/refs/heads/main/assets/Round%20Trip%20Time%20(ns).png" alt="Round Trip Time Stats" style="padding-top: 10px;">

## Implementation

The following is are screenshots from Perf of the main CPU hotspots for each thread. The number one bottleneck is the `mov` into the queue and out of the queue. The second most time consuming operation is the atomic load and store. This makes sense, as this is the primary work of the SPSC queue.

In the future, I will download the Intel microcode drivers and get a deeper understanding of how exactly the code is executing. Other SPSC queues produce similar assembly code and have different performance characteristics. These differences will likely show up in the microcode analysis.

**Push Operation**

<img src="https://raw.githubusercontent.com/drogalis/SPSC-Queue/refs/heads/main/assets/perf-push.png" alt="Perf Push Analysis" style="padding-top: 10px; padding-bottom: 10px;">

**Pop Operation**

<img src="https://raw.githubusercontent.com/drogalis/SPSC-Queue/refs/heads/main/assets/perf-pop.png" alt="Perf Pop Analysis" style="padding-top: 10px;">

## Installing

**Required C++20 or higher.**

The library is header only. To install the header and the CMake package, run the commands below.

```
    $ mkdir build && cd build
    $ cmake ..
    $ make
    $ sudo make install
```

Then use it from CMake:

```cmake
find_package(SPSC-Queue REQUIRED)
target_link_libraries(my_app PRIVATE SPSC-Queue::SPSC-Queue)
```

Or add the source directory without installing:

```cmake
add_subdirectory(SPSC-Queue)
target_link_libraries(my_app PRIVATE SPSC-Queue::SPSC-Queue)
```

To build and run the tests:

```
    $ cmake -S . -B build -DSPSC_QUEUE_BUILD_TESTS=ON
    $ cmake --build build
    $ ctest --test-dir build
```

## Sources

Inspiration for the SPSC Queue came from the following sources:

- [Rigtorp SPSCQueue](https://github.com/rigtorp/SPSCQueue)
- [MoodyCamel ReaderWriterQueue](https://github.com/cameron314/readerwriterqueue)
- [Folly ProducerConsumerQueue](https://github.com/facebook/folly/blob/main/folly/ProducerConsumerQueue.h)
- [Boost SPSC Queue](https://www.boost.org/doc/libs/1_60_0/boost/lockfree/spsc_queue.hpp)

## License

This software is distributed under the MIT license. Please read [LICENSE](https://github.com/drogalis/SPSC-Queue/blob/main/LICENSE) for information on the software availability and distribution.
