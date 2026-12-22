// SPDX-License-Identifier: MIT
#include <FEXCore/Utils/SpinWaitLock.h>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <thread>

constexpr auto SleepAmount = std::chrono::milliseconds(250);

// The timed Wait counts its timeout in the timebase it uses internally. On
// arm64 that is CNTVCT_EL0, and CLOCK_MONOTONIC (high_resolution_clock) can be
// NTP-slewed against it: a GitHub-hosted ARM64 VM measured a full timeout as
// 249,997,341 ns. Measure the same counter there so the check is "the wait did
// not return before its timeout" without depending on clock slew.
template<typename T>
static void RequireTimedWaitFullTimeout() {
  T Test {};
#ifdef ARCHITECTURE_arm64
  const auto Begin = FEXCore::Utils::SpinWaitLock::GetCycleCounter();
  FEXCore::Utils::SpinWaitLock::Wait(&Test, T {1}, SleepAmount);
  const auto Elapsed = FEXCore::Utils::SpinWaitLock::GetCycleCounter() - Begin;

  // The futex spinwait needs to have slept for at /least/ the amount specified. It will always run slightly late.
  REQUIRE(Elapsed >= FEXCore::Utils::SpinWaitLock::ConvertNanosecondsToCycles(SleepAmount));
#else
  auto now = std::chrono::high_resolution_clock::now();
  FEXCore::Utils::SpinWaitLock::Wait(&Test, T {1}, SleepAmount);
  auto end = std::chrono::high_resolution_clock::now();
  auto diff = end - now;

  // The futex spinwait needs to have slept for at /least/ the amount specified. It will always run slightly late.
  REQUIRE(std::chrono::duration_cast<std::chrono::nanoseconds>(diff) >= std::chrono::duration_cast<std::chrono::nanoseconds>(SleepAmount));
#endif
}

TEST_CASE("FutexSpin-Timed-8bit") {
  RequireTimedWaitFullTimeout<uint8_t>();
}

TEST_CASE("FutexSpin-Sleep-8bit") {
  constexpr auto SleepAmount = std::chrono::seconds(1);

  uint8_t Test {};
  std::atomic<uint8_t> ActualSpinLoop {};
  std::chrono::nanoseconds SleptAmount;

  std::thread t([&Test, &SleptAmount, &ActualSpinLoop]() {
    auto now = std::chrono::high_resolution_clock::now();
    ActualSpinLoop.store(1);
    FEXCore::Utils::SpinWaitLock::Wait(&Test, 1);
    auto end = std::chrono::high_resolution_clock::now();
    SleptAmount = end - now;
  });

  // Wait until the second thread lets us know to stop waiting sleeping.
  while (ActualSpinLoop.load() == 0)
    ;

  // sleep this thread for the sleep amount.
  std::this_thread::sleep_for(SleepAmount);

  // Set the futex
  FEXCore::Utils::SpinWaitLock::lock(&Test);

  // Wait for the thread to get done.
  t.join();

  // The futex spinwait needs to have slept for at /least/ the amount specified. It will always run slightly late.
  REQUIRE(SleptAmount >= std::chrono::duration_cast<std::chrono::nanoseconds>(SleepAmount));
}

TEST_CASE("FutexSpin-Timed-16bit") {
  RequireTimedWaitFullTimeout<uint16_t>();
}

TEST_CASE("FutexSpin-Timed-32bit") {
  RequireTimedWaitFullTimeout<uint32_t>();
}

TEST_CASE("FutexSpin-Timed-64bit") {
  RequireTimedWaitFullTimeout<uint64_t>();
}
