// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <FEXCore/fextl/string.h>
#include <memory>

namespace FEXCore::Core {
struct CpuStateFrame;
}

namespace FEXCore::Telemetry {

// These events describe completed guest memory operations, not host memory
// transactions. The event's address is always in the guest address space.
enum class MemoryAccessDirection : uint8_t {
  Read,
  Write,
  ReadWrite,
  Prefetch,
  CacheMaintenance,
};

enum class MemoryAccessClass : uint8_t {
  Scalar,
  Pair,
  Vector,
  MaskedVector,
  Gather,
  Repeated,
  Atomic,
};

enum MemoryAccessEventFlags : uint8_t {
  MEMORY_ACCESS_EVENT_HAS_GUEST_RIP = 1U << 0,
};

struct MemoryAccessEvent final {
  uint64_t GuestRIP {};
  uint64_t GuestAddress {};
  uint32_t SizeBytes {};
  MemoryAccessDirection Direction {MemoryAccessDirection::Read};
  MemoryAccessClass Class {MemoryAccessClass::Scalar};
  uint8_t Flags {};
  uint8_t Reserved {};

  [[nodiscard]]
  bool HasGuestRIP() const noexcept {
    return (Flags & MEMORY_ACCESS_EVENT_HAS_GUEST_RIP) != 0;
  }
};

static_assert(std::is_trivially_copyable_v<MemoryAccessEvent>);
static_assert(sizeof(MemoryAccessEvent) == 24);

// A bounded single-producer/single-consumer queue for per-emulated-thread
// telemetry. The JIT thread is the only producer; a session drainer is the
// only consumer. TryPush is deliberately non-blocking: false means the event
// was dropped and is reflected in GetDroppedEvents().
template<typename T, size_t Capacity>
class SPSCEventBuffer final {
  static_assert(Capacity > 0);
  static_assert(std::is_default_constructible_v<T>);
  static_assert(std::is_nothrow_copy_assignable_v<T>);
  static_assert(std::is_trivially_copyable_v<T>);

public:
  SPSCEventBuffer() = default;
  SPSCEventBuffer(const SPSCEventBuffer&) = delete;
  SPSCEventBuffer& operator=(const SPSCEventBuffer&) = delete;

  [[nodiscard]]
  bool TryPush(const T& Event) noexcept {
    const auto Write = WriteIndex.load(std::memory_order_relaxed);
    const auto Read = ReadIndex.load(std::memory_order_acquire);

    if (Write - Read >= Capacity) {
      DroppedEvents.fetch_add(1, std::memory_order_relaxed);
      return false;
    }

    Events[Write % Capacity] = Event;
    WriteIndex.store(Write + 1, std::memory_order_release);
    return true;
  }

  [[nodiscard]]
  bool TryPop(T& Event) noexcept {
    const auto Read = ReadIndex.load(std::memory_order_relaxed);
    const auto Write = WriteIndex.load(std::memory_order_acquire);

    if (Read == Write) {
      return false;
    }

    Event = Events[Read % Capacity];
    ReadIndex.store(Read + 1, std::memory_order_release);
    return true;
  }

  [[nodiscard]]
  uint64_t GetDroppedEvents() const noexcept {
    return DroppedEvents.load(std::memory_order_relaxed);
  }

  // This is an approximate snapshot when producer and consumer are active.
  [[nodiscard]]
  size_t GetSizeApproximate() const noexcept {
    const auto Read = ReadIndex.load(std::memory_order_acquire);
    const auto Write = WriteIndex.load(std::memory_order_acquire);
    const auto Size = Write - Read;
    return Size > Capacity ? Capacity : static_cast<size_t>(Size);
  }

  [[nodiscard]]
  static constexpr size_t GetCapacity() noexcept {
    return Capacity;
  }

private:
  alignas(64) std::atomic<uint64_t> WriteIndex {};
  alignas(64) std::atomic<uint64_t> ReadIndex {};
  alignas(64) std::atomic<uint64_t> DroppedEvents {};
  std::array<T, Capacity> Events {};
};

// Session-owned recorder. The JIT thread is the sole producer; the telemetry
// worker is the sole consumer. Recorder lifetime extends past guest-thread
// destruction so queued events can still be drained.
class MemoryAccessRecorder final {
public:
  explicit MemoryAccessRecorder(uint64_t ID, bool Is64BitGuest) noexcept
    : ThreadID {ID}
    , Is64BitGuest {Is64BitGuest} {}

  [[nodiscard]] bool TryPopEvent(MemoryAccessEvent& Event) noexcept {
    return Events.TryPop(Event);
  }

  [[nodiscard]] uint64_t GetDroppedEvents() const noexcept {
    return Events.GetDroppedEvents();
  }

  [[nodiscard]] size_t GetPendingEventsApproximate() const noexcept {
    return Events.GetSizeApproximate();
  }

  [[nodiscard]] uint64_t GetThreadID() const noexcept {
    return ThreadID;
  }

  [[nodiscard]] bool Is64BitGuestISA() const noexcept {
    return Is64BitGuest;
  }

  [[nodiscard]] bool IsRetired() const noexcept {
    return Retired.load(std::memory_order_acquire);
  }

private:
  friend MemoryAccessRecorder* RegisterMemoryAccessThread(bool Is64BitGuest);
  friend void RetireMemoryAccessThread(MemoryAccessRecorder* Recorder) noexcept;
  friend void RecordMemoryAccess(Core::CpuStateFrame* Frame, uint64_t GuestRIP, uint64_t GuestAddress,
                                 uint32_t SizeAndDirection) noexcept;
  friend void ShutdownMemoryAccessTelemetry(const fextl::string& ApplicationName);

  static constexpr size_t EVENT_CAPACITY = 8192;
  uint64_t ThreadID {};
  bool Is64BitGuest {};
  std::atomic<bool> Retired {};
  SPSCEventBuffer<MemoryAccessEvent, EVENT_CAPACITY> Events;
};

#ifndef FEX_DISABLE_TELEMETRY
void InitializeMemoryAccessTelemetry();
void ShutdownMemoryAccessTelemetry(const fextl::string& ApplicationName);
void PauseMemoryAccessTelemetryForFork();
void ResumeMemoryAccessTelemetryAfterFork();
void DisableMemoryAccessTelemetryAfterFork();
MemoryAccessRecorder* RegisterMemoryAccessThread(bool Is64BitGuest);
void RetireMemoryAccessThread(MemoryAccessRecorder* Recorder) noexcept;

// SizeAndDirection: bits 0..7 = access width in bytes; bit 8 = write; bit 9 = guest RIP valid.
void RecordMemoryAccess(Core::CpuStateFrame* Frame, uint64_t GuestRIP, uint64_t GuestAddress,
                        uint32_t SizeAndDirection) noexcept;
#else
inline void InitializeMemoryAccessTelemetry() {}
inline void ShutdownMemoryAccessTelemetry(const fextl::string&) {}
inline void PauseMemoryAccessTelemetryForFork() {}
inline void ResumeMemoryAccessTelemetryAfterFork() {}
inline void DisableMemoryAccessTelemetryAfterFork() {}
inline MemoryAccessRecorder* RegisterMemoryAccessThread(bool) { return nullptr; }
inline void RetireMemoryAccessThread(MemoryAccessRecorder*) noexcept {}
inline void RecordMemoryAccess(Core::CpuStateFrame*, uint64_t, uint64_t, uint32_t) noexcept {}
#endif

} // namespace FEXCore::Telemetry
