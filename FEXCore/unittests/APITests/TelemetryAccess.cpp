// SPDX-License-Identifier: MIT
#include <FEXCore/Utils/TelemetryAccess.h>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <thread>

using namespace FEXCore::Telemetry;

TEST_CASE("Memory access telemetry event records guest-space metadata") {
  MemoryAccessEvent Event {
    .GuestRIP = 0x401000,
    .GuestAddress = 0x7fff00001000,
    .SizeBytes = 8,
    .Direction = MemoryAccessDirection::Read,
    .Class = MemoryAccessClass::Scalar,
    .Flags = MEMORY_ACCESS_EVENT_HAS_GUEST_RIP,
  };

  CHECK(Event.HasGuestRIP());
  CHECK(Event.GuestRIP == 0x401000);
  CHECK(Event.GuestAddress == 0x7fff00001000);
  CHECK(Event.SizeBytes == 8);
  CHECK(Event.Direction == MemoryAccessDirection::Read);
  CHECK(Event.Class == MemoryAccessClass::Scalar);
}

#ifndef FEX_DISABLE_TELEMETRY
TEST_CASE("Memory access retirement ignores unregistered recorders") {
  MemoryAccessRecorder Recorder {7, true};

  CHECK_FALSE(Recorder.IsRetired());
  RetireMemoryAccessThread(&Recorder);
  CHECK_FALSE(Recorder.IsRetired());
}
#endif

TEST_CASE("SPSC event buffer preserves FIFO order and counts overflow") {
  SPSCEventBuffer<MemoryAccessEvent, 4> Buffer;

  for (uint64_t i = 0; i < Buffer.GetCapacity(); ++i) {
    MemoryAccessEvent Event {
      .GuestAddress = 0x1000 + i,
      .SizeBytes = 4,
      .Direction = MemoryAccessDirection::Read,
      .Class = MemoryAccessClass::Scalar,
    };
    REQUIRE(Buffer.TryPush(Event));
  }

  MemoryAccessEvent Overflow {};
  CHECK_FALSE(Buffer.TryPush(Overflow));
  CHECK(Buffer.GetDroppedEvents() == 1);
  CHECK(Buffer.GetSizeApproximate() == 4);

  MemoryAccessEvent Out {};
  for (uint64_t i = 0; i < Buffer.GetCapacity(); ++i) {
    REQUIRE(Buffer.TryPop(Out));
    CHECK(Out.GuestAddress == 0x1000 + i);
  }
  CHECK_FALSE(Buffer.TryPop(Out));
  CHECK(Buffer.GetSizeApproximate() == 0);

  // Consuming entries makes their slots available again.
  REQUIRE(Buffer.TryPush(MemoryAccessEvent {.GuestAddress = 0x2000}));
  REQUIRE(Buffer.TryPop(Out));
  CHECK(Out.GuestAddress == 0x2000);
  CHECK(Buffer.GetDroppedEvents() == 1);
}

TEST_CASE("SPSC event buffer supports concurrent producer and consumer") {
  constexpr uint64_t NumEvents = 50000;
  SPSCEventBuffer<MemoryAccessEvent, 128> Buffer;
  std::atomic<bool> ProducerDone {};
  std::atomic<uint64_t> SuccessfulPushes {};

  std::thread Producer([&] {
    for (uint64_t i = 0; i < NumEvents; ++i) {
      MemoryAccessEvent Event {
        .GuestAddress = i + 1,
        .SizeBytes = 1,
        .Direction = (i & 1) ? MemoryAccessDirection::Write : MemoryAccessDirection::Read,
        .Class = MemoryAccessClass::Scalar,
      };
      if (Buffer.TryPush(Event)) {
        SuccessfulPushes.fetch_add(1, std::memory_order_relaxed);
      }
    }
    ProducerDone.store(true, std::memory_order_release);
  });

  uint64_t Consumed {};
  uint64_t PreviousAddress {};
  bool First = true;
  MemoryAccessEvent Event {};

  while (!ProducerDone.load(std::memory_order_acquire) || Buffer.GetSizeApproximate() != 0) {
    if (!Buffer.TryPop(Event)) {
      std::this_thread::yield();
      continue;
    }

    if (!First) {
      CHECK(Event.GuestAddress > PreviousAddress);
    }

    First = false;
    PreviousAddress = Event.GuestAddress;
    ++Consumed;
  }

  Producer.join();

  CHECK(Consumed == SuccessfulPushes.load(std::memory_order_relaxed));
  CHECK(Consumed + Buffer.GetDroppedEvents() == NumEvents);
}
