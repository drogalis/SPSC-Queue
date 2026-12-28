#include <dro/spsc-queue.hpp>

int main() {
  dro::SPSCQueue<int> queue(4);
  queue.push(42);

  int value = 0;
  if (!queue.try_pop(value) || value != 42) {
    return 1;
  }

  dro::SPSCQueue<int, 4> stack_queue;
  stack_queue.emplace(7);
  if (!stack_queue.try_pop(value) || value != 7) {
    return 1;
  }

  return 0;
}
