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

#ifndef DRO_SPSC_QUEUE
#define DRO_SPSC_QUEUE

#include <array>       // for std::array
#include <atomic>      // for atomic, memory_order
#include <concepts>    // for concept, requires
#include <cstddef>     // for size_t
#include <limits>      // for numeric_limits
#include <memory>      // for std::allocator, std::allocator_traits
#include <new>         // for std::hardware_destructive_interference_size
#include <stdexcept>   // for std::logic_error
#include <type_traits> // for std::is_default_constructible
#include <utility>     // for forward
#include <vector>      // for vector

namespace dro {

namespace details {

// Keep the x86-64 layout independent of compiler tuning flags.
#if !defined(_M_ARM64EC) &&                                                    \
    (defined(__x86_64__) || defined(_M_X64) || defined(_M_AMD64))
static constexpr std::size_t cacheLineSize = 64;
#elif defined(__cpp_lib_hardware_interference_size)
// Preserve the target-specific layout on other architectures.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winterference-size"
#endif
static constexpr std::size_t cacheLineSize =
    std::hardware_destructive_interference_size;
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
#else
static constexpr std::size_t cacheLineSize = 64;
#endif

static constexpr std::size_t MAX_BYTES_ON_STACK = 2'097'152; // 2 MBs

template <typename T>
concept SPSC_Type =
    std::is_default_constructible_v<T> && std::is_nothrow_destructible_v<T> &&
    (std::is_move_assignable_v<T> || std::is_copy_assignable_v<T>);

template <typename T>
concept SPSC_NoThrow_Assign =
    (std::is_move_assignable_v<T> ? std::is_nothrow_move_assignable_v<T>
                                  : std::is_nothrow_assignable_v<T &, T &>);

template <typename T, typename... Args>
concept SPSC_NoThrow_Type =
    std::is_nothrow_constructible_v<T, Args &&...> && SPSC_NoThrow_Assign<T>;

// Prevents Stack Overflow
template <typename T, std::size_t N>
concept MAX_STACK_SIZE = (N <= (MAX_BYTES_ON_STACK / sizeof(T)));

// Memory Allocated on the Heap (Default Option)
template <SPSC_Type T, typename Allocator = std::allocator<T>>
struct HeapBuffer {
  // vector<bool> can put the producer's and consumer's slots in the same word.
  using slot_type =
      std::conditional_t<std::is_same_v<T, bool>, unsigned char, T>;
  using slot_allocator = typename std::allocator_traits<
      Allocator>::template rebind_alloc<slot_type>;

  const std::size_t capacity_;
  std::vector<slot_type, slot_allocator> buffer_;

  static constexpr std::size_t padding = ((cacheLineSize - 1) / sizeof(T)) + 1;
  static constexpr std::size_t MAX_SIZE_T =
      std::numeric_limits<std::size_t>::max();

  explicit HeapBuffer(const std::size_t capacity,
                      const Allocator &allocator = Allocator())
      : capacity_(checked_capacity(capacity)),
        buffer_(capacity_ + (2 * padding), slot_allocator(allocator)) {}

  static std::size_t checked_capacity(std::size_t capacity) {
    if (capacity < 1) {
      throw std::logic_error("Capacity must be a positive number; Heap "
                             "allocations require capacity argument");
    }
    // (2 * padding) is for preventing cache contention between adjacent memory
    if (capacity > MAX_SIZE_T - (2 * padding) - 1) {
      throw std::overflow_error(
          "Capacity with padding exceeds std::size_t. Reduce size of queue.");
    }
    return capacity + 1; // Leave one slot empty to distinguish full from empty.
  }

  ~HeapBuffer() = default;
  // Non-Copyable and Non-Movable
  HeapBuffer(const HeapBuffer &lhs) = delete;
  HeapBuffer &operator=(const HeapBuffer &lhs) = delete;
  HeapBuffer(HeapBuffer &&lhs) = delete;
  HeapBuffer &operator=(HeapBuffer &&lhs) = delete;
};

// Memory Allocated on the Stack
template <SPSC_Type T, std::size_t N, typename Allocator = std::allocator<T>>
struct StackBuffer {
  // +1 prevents live lock e.g. reader and writer share 1 slot for size 1
  static constexpr std::size_t capacity_{N + 1};
  static constexpr std::size_t padding = ((cacheLineSize - 1) / sizeof(T)) + 1;
  // (2 * padding) is for preventing cache contention between adjacent memory
  std::array<T, capacity_ + (2 * padding)> buffer_;

  explicit StackBuffer(const std::size_t capacity,
                       [[maybe_unused]] const Allocator &allocator = Allocator()) {
    if (capacity) {
      throw std::invalid_argument(
          "Capacity in constructor is ignored for stack allocations");
    }
  }

  ~StackBuffer() = default;
  // Non-Copyable and Non-Movable
  StackBuffer(const StackBuffer &lhs) = delete;
  StackBuffer &operator=(const StackBuffer &lhs) = delete;
  StackBuffer(StackBuffer &&lhs) = delete;
  StackBuffer &operator=(StackBuffer &&lhs) = delete;
};

} // namespace details

template <details::SPSC_Type T, std::size_t N = 0,
          typename Allocator = std::allocator<T>>
  requires details::MAX_STACK_SIZE<T, N>
class SPSCQueue
    : public std::conditional_t<N == 0, details::HeapBuffer<T, Allocator>,
                                details::StackBuffer<T, N, Allocator>> {
private:
  using base_type =
      std::conditional_t<N == 0, details::HeapBuffer<T, Allocator>,
                         details::StackBuffer<T, N, Allocator>>;
  using slot_type = typename decltype(base_type::buffer_)::value_type;
  static constexpr bool is_stack_v = (N > 0);
  static constexpr bool is_pow2_stack_v = is_stack_v && (((N + 1) & N) == 0);

  struct alignas(details::cacheLineSize) WriterCacheLine {
    std::atomic<std::size_t> writeIndex_{0};
    std::size_t readIndexCache_{0};
    // Keep ring base pointer and capacity on the writer's exclusive cache line
    slot_type *const dataCache_;
    const std::size_t capacityCache_;
  } writer_;

  struct alignas(details::cacheLineSize) ReaderCacheLine {
    std::atomic<std::size_t> readIndex_{0};
    std::size_t writeIndexCache_{0};
    // Keep ring base pointer and capacity on the reader's exclusive cache line
    slot_type *const dataCache_;
    const std::size_t capacityCache_;
  } reader_;

  [[nodiscard]] static constexpr std::size_t
  next_index(std::size_t index, [[maybe_unused]] std::size_t cap) noexcept {
    if constexpr (is_pow2_stack_v) {
      return (index + 1) & N;
    } else if constexpr (is_stack_v) {
      const std::size_t next = index + 1;
      return (next == base_type::capacity_) ? 0 : next;
    } else {
      const std::size_t next = index + 1;
      return (next == cap) ? 0 : next;
    }
  }

public:
  explicit SPSCQueue(const std::size_t capacity = 0,
                     const Allocator &allocator = Allocator())
      : base_type(capacity, allocator),
        writer_{0, 0, ring_data(), base_type::capacity_},
        reader_{0, 0, ring_data(), base_type::capacity_} {}

  ~SPSCQueue() = default;
  // Non-Copyable and Non-Movable
  SPSCQueue(const SPSCQueue &lhs) = delete;
  SPSCQueue &operator=(const SPSCQueue &lhs) = delete;
  SPSCQueue(SPSCQueue &&lhs) = delete;
  SPSCQueue &operator=(SPSCQueue &&lhs) = delete;

  template <typename... Args>
    requires std::constructible_from<T, Args &&...>
  void emplace(Args &&...args) noexcept(
      noexcept(write_value(0, std::forward<Args>(args)...))) {
    const auto writeIndex = writer_.writeIndex_.load(std::memory_order_relaxed);
    const auto nextWriteIndex = next_index(writeIndex, writer_.capacityCache_);

    // Loop while waiting for reader to catch up
    while (nextWriteIndex == writer_.readIndexCache_) {
      writer_.readIndexCache_ =
          reader_.readIndex_.load(std::memory_order_acquire);
    }
    write_value(writeIndex, std::forward<Args>(args)...);
    writer_.writeIndex_.store(nextWriteIndex, std::memory_order_release);
  }

  template <typename... Args>
    requires std::constructible_from<T, Args &&...>
  void force_emplace(Args &&...args) noexcept(
      noexcept(write_value(0, std::forward<Args>(args)...))) {
    const auto writeIndex = writer_.writeIndex_.load(std::memory_order_relaxed);
    const auto nextWriteIndex = next_index(writeIndex, writer_.capacityCache_);

    write_value(writeIndex, std::forward<Args>(args)...);
    writer_.writeIndex_.store(nextWriteIndex, std::memory_order_release);
  }

  template <typename... Args>
    requires std::constructible_from<T, Args &&...>
  [[nodiscard]] bool try_emplace(Args &&...args) noexcept(
      noexcept(write_value(0, std::forward<Args>(args)...))) {
    const auto writeIndex = writer_.writeIndex_.load(std::memory_order_relaxed);
    const auto nextWriteIndex = next_index(writeIndex, writer_.capacityCache_);

    // Check reader cache and if actually equal then fail to write
    if (nextWriteIndex == writer_.readIndexCache_) {
      writer_.readIndexCache_ =
          reader_.readIndex_.load(std::memory_order_acquire);
      if (nextWriteIndex == writer_.readIndexCache_) {
        return false;
      }
    }
    write_value(writeIndex, std::forward<Args>(args)...);
    writer_.writeIndex_.store(nextWriteIndex, std::memory_order_release);
    return true;
  }

  void push(const T &val) noexcept(noexcept(emplace(val)))
    requires std::constructible_from<T, const T &>
  {
    emplace(val);
  }

  template <typename P>
    requires std::constructible_from<T, P &&>
  void push(P &&val) noexcept(noexcept(emplace(std::forward<P>(val)))) {
    emplace(std::forward<P>(val));
  }

  void force_push(const T &val) noexcept(noexcept(force_emplace(val)))
    requires std::constructible_from<T, const T &>
  {
    force_emplace(val);
  }

  template <typename P>
    requires std::constructible_from<T, P &&>
  void
  force_push(P &&val) noexcept(noexcept(force_emplace(std::forward<P>(val)))) {
    force_emplace(std::forward<P>(val));
  }

  [[nodiscard]] bool try_push(const T &val) noexcept(noexcept(try_emplace(val)))
    requires std::constructible_from<T, const T &>
  {
    return try_emplace(val);
  }

  template <typename P>
    requires std::constructible_from<T, P &&>
  [[nodiscard]] bool
  try_push(P &&val) noexcept(noexcept(try_emplace(std::forward<P>(val)))) {
    return try_emplace(std::forward<P>(val));
  }

  void pop(T &val) noexcept(noexcept(read_value(0, val))) {
    const auto readIndex = reader_.readIndex_.load(std::memory_order_relaxed);

    // Loop while waiting for writer to enqueue
    while (readIndex == reader_.writeIndexCache_) {
      reader_.writeIndexCache_ =
          writer_.writeIndex_.load(std::memory_order_acquire);
    }
    read_value(readIndex, val);

    const auto nextReadIndex = next_index(readIndex, reader_.capacityCache_);
    reader_.readIndex_.store(nextReadIndex, std::memory_order_release);
  }

  [[nodiscard]] bool try_pop(T &val) noexcept(noexcept(read_value(0, val))) {
    const auto readIndex = reader_.readIndex_.load(std::memory_order_relaxed);

    // Check writer cache and if actually equal then fail to read
    if (readIndex == reader_.writeIndexCache_) {
      reader_.writeIndexCache_ =
          writer_.writeIndex_.load(std::memory_order_acquire);
      if (readIndex == reader_.writeIndexCache_) {
        return false;
      }
    }

    read_value(readIndex, val);
    const auto nextReadIndex = next_index(readIndex, reader_.capacityCache_);
    reader_.readIndex_.store(nextReadIndex, std::memory_order_release);
    return true;
  }

  [[nodiscard]] std::size_t size() const noexcept {
    const auto writeIndex = writer_.writeIndex_.load(std::memory_order_acquire);
    const auto readIndex = reader_.readIndex_.load(std::memory_order_acquire);

    // This method prevents conversion to std::ptrdiff_t (a signed type)
    if (writeIndex >= readIndex) {
      return writeIndex - readIndex;
    }
    return (base_type::capacity_ - readIndex) + writeIndex;
  }

  [[nodiscard]] bool empty() const noexcept {
    return writer_.writeIndex_.load(std::memory_order_acquire) ==
           reader_.readIndex_.load(std::memory_order_acquire);
  }

  [[nodiscard]] std::size_t capacity() const noexcept {
    return base_type::capacity_ - 1;
  }

private:
  // Note: The "+ padding" is a constant offset used to prevent false sharing
  // with memory in front of the SPSC allocations
  [[nodiscard]] slot_type *ring_data() noexcept {
    if constexpr (is_stack_v) {
      return nullptr;
    } else {
      return base_type::buffer_.data() + base_type::padding;
    }
  }

  [[nodiscard]] slot_type &writer_slot(std::size_t index) noexcept {
    if constexpr (is_stack_v) {
      return base_type::buffer_[index + base_type::padding];
    } else {
      return writer_.dataCache_[index];
    }
  }

  [[nodiscard]] slot_type &reader_slot(std::size_t index) noexcept {
    if constexpr (is_stack_v) {
      return base_type::buffer_[index + base_type::padding];
    } else {
      return reader_.dataCache_[index];
    }
  }

  void read_value(std::size_t readIndex, T &val) noexcept(
      details::SPSC_NoThrow_Assign<T>) {
    if constexpr (std::is_move_assignable_v<T>) {
      val = std::move(reader_slot(readIndex));
    } else {
      val = reader_slot(readIndex);
    }
  }

  template <typename U>
    requires(std::same_as<T, U> && std::is_assignable_v<T &, U &&>)
  void write_value(std::size_t writeIndex,
                   U &&val) noexcept(std::is_nothrow_assignable_v<T &, U &&>) {
    writer_slot(writeIndex) = std::forward<U>(val);
  }

  template <typename... Args>
    requires(std::constructible_from<T, Args && ...>)
  void write_value(std::size_t writeIndex, Args &&...args) noexcept(
      details::SPSC_NoThrow_Type<T, Args &&...>) {
    if constexpr (std::is_move_assignable_v<T>) {
      writer_slot(writeIndex) = T(std::forward<Args>(args)...);
    } else {
      T copyOnly(std::forward<Args>(args)...);
      writer_slot(writeIndex) = copyOnly;
    }
  }
};

} // namespace dro
#endif
