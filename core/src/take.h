// Internal: recording an automation curve (API.md §4b). While one is
// armed, moving its control on the page, or the bend or mod wheel, takes the
// curve over: every voice hears the hand, and the audio thread reports each
// move at the step it was heard. The page turns that into a curve, writes it,
// and says so; until then the hand's last value holds, so the old curve is
// never heard in between. autoplay.cpp runs it.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "synthkit/engine.h"

namespace sk::detail {

// Single-producer, single-consumer; no locks, no allocation. Full: drops.
template <typename T, std::size_t N>
class SpscRing {
 public:
  bool push(const T& v) {
    const std::size_t h = head_.load(std::memory_order_relaxed), next = (h + 1) % N;
    if (next == tail_.load(std::memory_order_acquire)) return false;
    buf_[h] = v;
    head_.store(next, std::memory_order_release);
    return true;
  }
  bool pop(T& v) {
    const std::size_t t = tail_.load(std::memory_order_relaxed);
    if (t == head_.load(std::memory_order_acquire)) return false;
    v = buf_[t];
    tail_.store((t + 1) % N, std::memory_order_release);
    return true;
  }

 private:
  std::array<T, N> buf_{};
  std::atomic<std::size_t> head_{0}, tail_{0};
};

struct TakeCommand {
  enum class Type : uint8_t { Arm, Touch, LetGo, Written } type = Type::Arm;
  AutomationArm arm;
  float value = 0;
};

struct AutoTake {
  SpscRing<TakeCommand, 256> in;       // page -> audio
  SpscRing<AutomationMove, 1024> out;  // audio -> page

  // Audio thread only.
  AutomationArm arm;           // arm.layer 0: nothing armed
  bool on = false;             // the hand has it
  double wait = 0;             // seconds left to hold the last value, for the page to write the take
  float value = 0, heard = 0;  // the hand's value, and what's heard of it (gliding a few ms)
  int from = 0;                // whose curve: the arpeggiator's (1) or the sequencer's (2)
  int layer = -1;              // the one being recorded (it can be disarmed meanwhile)
  int lane = -1;
  uint64_t serial = 0;
  int pattern = 0;
  int loop = 1;                // steps
  double start = 0, pos = 0, moved = 0;   // steps since the lane began: the take's start, now, the last move
  double still = 0, told = 0;  // seconds since it last moved, and since the page heard
  bool live() const { return on || wait > 0; }
};

}  // namespace sk::detail
