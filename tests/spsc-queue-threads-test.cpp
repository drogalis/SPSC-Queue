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

#undef NDEBUG // Keep assertions active in Release builds.
#include <cassert>
#include <cstddef>
#include <string>
#include <thread>

#include <dro/spsc-queue.hpp>

template <typename MakeValue>
void test_fifo(std::size_t capacity, MakeValue make_value) {
  using T = decltype(make_value(0));
  dro::SPSCQueue<T> queue(capacity);
  constexpr int count = 8192;
  std::thread producer([&] {
    for (int i = 0; i < count; ++i) {
      const T value = make_value(i);
      if (i % 2 == 0) {
        queue.push(value);
      } else {
        while (!queue.try_push(value)) {
          std::this_thread::yield();
        }
      }
    }
  });

  T value{};
  for (int i = 0; i < count; ++i) {
    if (i % 3 == 0) {
      queue.pop(value);
    } else {
      while (!queue.try_pop(value)) {
        std::this_thread::yield();
      }
    }
    assert(value == make_value(i));
  }
  producer.join();
  assert(queue.empty());
}

int main() {
  for (std::size_t capacity : {1u, 2u, 3u, 16u, 1024u}) {
    test_fifo(capacity, [](int i) { return i; });
    test_fifo(capacity, [](int i) { return i % 7 < 3; });
    test_fifo(capacity,
              [](int i) { return std::string(32, 'x') + std::to_string(i); });
  }
}
