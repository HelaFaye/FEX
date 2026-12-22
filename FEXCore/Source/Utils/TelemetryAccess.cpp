// SPDX-License-Identifier: MIT
#include <FEXCore/Config/Config.h>
#include <FEXCore/Core/CoreState.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <FEXCore/Utils/File.h>
#include <FEXCore/Utils/TelemetryAccess.h>
#include <FEXCore/fextl/fmt.h>
#include <FEXHeaderUtils/Filesystem.h>

#include "Utils/Config.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace FEXCore::Telemetry {
#ifndef FEX_DISABLE_TELEMETRY
namespace {
constexpr uint64_t MAX_OUTPUT_BYTES = 512ULL * 1024 * 1024;
constexpr size_t OUTPUT_BUFFER_SIZE = 64 * 1024;

std::mutex RecorderMutex;
std::vector<std::unique_ptr<MemoryAccessRecorder>> Recorders;
std::thread DrainThread;
std::atomic<bool> SessionStarted {};
std::atomic<uint64_t> ActiveMemoryAccessCallbacks {};
std::atomic<bool> StopDrain {};
std::atomic<bool> PauseRequested {};
std::atomic<bool> AppendExisting {};
std::atomic<uint64_t> NextThreadID {1};
std::atomic<uint64_t> TotalWrittenEvents {};
std::atomic<uint64_t> TotalRetiredBufferDrops {};
std::atomic<uint64_t> TotalMissingGuestRIPEvents {};
std::atomic<uint64_t> TotalOutputLimitDrops {};
std::atomic<uint64_t> TotalWriteErrors {};
bool RecorderRegistryLockedForFork {};
fextl::string SpoolPath;

class ActiveCallbackGuard final {
public:
  explicit ActiveCallbackGuard(std::atomic<uint64_t>& Counter) noexcept
    : Counter {Counter} {}
  ~ActiveCallbackGuard() {
    Counter.fetch_sub(1, std::memory_order_release);
  }

  ActiveCallbackGuard(const ActiveCallbackGuard&) = delete;
  ActiveCallbackGuard& operator=(const ActiveCallbackGuard&) = delete;

private:
  std::atomic<uint64_t>& Counter;
};

void WaitForActiveMemoryAccessCallbacks() {
  while (ActiveMemoryAccessCallbacks.load(std::memory_order_acquire) != 0) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

void* DrainMemoryAccessEvents(void*);

void StartDrainThread(bool Append) {
  AppendExisting.store(Append, std::memory_order_release);
  PauseRequested.store(false, std::memory_order_release);
  StopDrain.store(false, std::memory_order_release);
  DrainThread = std::thread(DrainMemoryAccessEvents, nullptr);
}

void* DrainMemoryAccessEvents(void*) {
  auto Modes = FEXCore::File::FileModes::WRITE | FEXCore::File::FileModes::CREATE;
  if (!AppendExisting.load(std::memory_order_acquire)) {
    Modes = Modes | FEXCore::File::FileModes::TRUNCATE;
  }
  FEXCore::File::File Output(SpoolPath.c_str(), Modes);
  bool OutputAvailable = Output.IsValid();
  uint64_t OutputBytes = OutputAvailable ? std::max<ssize_t>(0, Output.Size()) : 0;
  uint64_t WrittenEvents {};
  uint64_t MissingGuestRIPEvents {};
  uint64_t OutputLimitDrops {};
  uint64_t WriteErrors {};

  constexpr char Header[] =
    "{\"type\":\"metadata\",\"schema\":\"fex-memory-access-jsonl-v1\","
    "\"backend\":\"fex-aarch64-jit\",\"host_isa\":\"aarch64\","
    "\"guest_isa\":\"per-event\",\"address_space\":\"guest_linear\","
    "\"event_semantics\":\"completed_ir_memory_operation\","
    "\"coverage\":\"scalar_gpr_load_store_1_2_4_8_bytes_only\"}\n";

  if (OutputAvailable && !AppendExisting.load(std::memory_order_acquire)) {
    const auto Written = Output.Write(Header, sizeof(Header) - 1);
    OutputAvailable = Written == static_cast<ssize_t>(sizeof(Header) - 1);
    if (OutputAvailable) {
      OutputBytes += Written;
    } else {
      ++WriteErrors;
    }
  } else if (OutputAvailable && Output.Seek(0, FEXCore::File::SeekOp::END) < 0) {
    OutputAvailable = false;
    ++WriteErrors;
  }

  std::array<char, OUTPUT_BUFFER_SIZE> Batch {};
  size_t BatchUsed {};
  uint64_t BatchEvents {};

  auto FlushBatch = [&] {
    if (BatchUsed == 0 || !OutputAvailable) {
      BatchUsed = 0;
      BatchEvents = 0;
      return;
    }

    const auto Written = Output.Write(Batch.data(), BatchUsed);
    if (Written != static_cast<ssize_t>(BatchUsed)) {
      OutputAvailable = false;
      ++WriteErrors;
    } else {
      OutputBytes += Written;
      WrittenEvents += BatchEvents;
    }
    BatchUsed = 0;
    BatchEvents = 0;
  };

  while (true) {
    bool DrainedAny {};
    bool PendingEvents {};

    {
      std::lock_guard Lock(RecorderMutex);
      for (auto RecorderIt = Recorders.begin(); RecorderIt != Recorders.end();) {
        const auto& Recorder = *RecorderIt;
        MemoryAccessEvent Event {};
        while (Recorder->TryPopEvent(Event)) {
          DrainedAny = true;

          if (!OutputAvailable) {
            continue;
          }

          const auto Direction = Event.Direction == MemoryAccessDirection::Write ? "write" : "read";
          const auto GuestISA = Recorder->Is64BitGuestISA() ? "x86_64" : "x86";
          if (!Event.HasGuestRIP()) {
            ++MissingGuestRIPEvents;
          }
          char GuestRIP[32] {};
          if (Event.HasGuestRIP()) {
            std::snprintf(GuestRIP, sizeof(GuestRIP), "\"0x%llx\"",
                          static_cast<unsigned long long>(Event.GuestRIP));
          } else {
            std::snprintf(GuestRIP, sizeof(GuestRIP), "null");
          }
          char Line[320] {};
          const int Length = std::snprintf(
            Line, sizeof(Line),
            "{\"type\":\"access\",\"thread_id\":%llu,\"guest_isa\":\"%s\","
            "\"guest_rip\":%s,\"guest_address\":\"0x%llx\","
            "\"size_bytes\":%u,\"direction\":\"%s\",\"class\":\"scalar\","
            "\"precision\":\"completed_ir_operation\"}\n",
            static_cast<unsigned long long>(Recorder->GetThreadID()), GuestISA, GuestRIP,
            static_cast<unsigned long long>(Event.GuestAddress),
            Event.SizeBytes, Direction);

          if (Length <= 0 || static_cast<size_t>(Length) >= sizeof(Line)) {
            ++WriteErrors;
            OutputAvailable = false;
            continue;
          }

          const auto LineLength = static_cast<size_t>(Length);
          if (OutputBytes + BatchUsed + LineLength > MAX_OUTPUT_BYTES - 4096) {
            ++OutputLimitDrops;
            continue;
          }

          if (BatchUsed + LineLength > Batch.size()) {
            FlushBatch();
          }

          std::memcpy(Batch.data() + BatchUsed, Line, LineLength);
          BatchUsed += LineLength;
          ++BatchEvents;
        }

        const bool RecorderPending = Recorder->GetPendingEventsApproximate() != 0;
        PendingEvents |= RecorderPending;
        if (Recorder->IsRetired() && !RecorderPending) {
          // Retirement happens after the guest thread stops producing. Preserve
          // its final drop count before releasing the session-owned ring.
          TotalRetiredBufferDrops.fetch_add(Recorder->GetDroppedEvents(), std::memory_order_relaxed);
          RecorderIt = Recorders.erase(RecorderIt);
        } else {
          ++RecorderIt;
        }
      }
    }

    if (BatchUsed >= Batch.size() / 2 || (DrainedAny && !PendingEvents) || StopDrain.load(std::memory_order_acquire)) {
      FlushBatch();
    }

    if (StopDrain.load(std::memory_order_acquire) && !PendingEvents) {
      // A final registry pass above drained every event published before shutdown.
      break;
    }

    if (!DrainedAny) {
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  }

  uint64_t BufferDrops = TotalRetiredBufferDrops.load(std::memory_order_relaxed);
  {
    std::lock_guard Lock(RecorderMutex);
    for (const auto& Recorder : Recorders) {
      BufferDrops += Recorder->GetDroppedEvents();
    }
  }

  TotalWrittenEvents.fetch_add(WrittenEvents, std::memory_order_relaxed);
  TotalMissingGuestRIPEvents.fetch_add(MissingGuestRIPEvents, std::memory_order_relaxed);
  TotalOutputLimitDrops.fetch_add(OutputLimitDrops, std::memory_order_relaxed);
  TotalWriteErrors.fetch_add(WriteErrors, std::memory_order_relaxed);

  if (OutputAvailable && !PauseRequested.load(std::memory_order_acquire)) {
    const auto AllWrittenEvents = TotalWrittenEvents.load(std::memory_order_relaxed);
    const auto AllMissingGuestRIPEvents = TotalMissingGuestRIPEvents.load(std::memory_order_relaxed);
    const auto AllOutputLimitDrops = TotalOutputLimitDrops.load(std::memory_order_relaxed);
    const auto AllWriteErrors = TotalWriteErrors.load(std::memory_order_relaxed);
    char Summary[512] {};
    const int Length = std::snprintf(
      Summary, sizeof(Summary),
      "{\"type\":\"summary\",\"events_written\":%llu,"
      "\"buffer_dropped_events\":%llu,\"missing_guest_rip_events\":%llu,\"output_limit_dropped_events\":%llu,"
      "\"write_errors\":%llu,\"output_truncated\":%s}\n",
      static_cast<unsigned long long>(AllWrittenEvents),
      static_cast<unsigned long long>(BufferDrops),
      static_cast<unsigned long long>(AllMissingGuestRIPEvents),
      static_cast<unsigned long long>(AllOutputLimitDrops),
      static_cast<unsigned long long>(AllWriteErrors),
      AllOutputLimitDrops == 0 ? "false" : "true");

    if (Length > 0 && static_cast<size_t>(Length) < sizeof(Summary)) {
      (void)Output.Write(Summary, static_cast<size_t>(Length));
    }
  }

  if (OutputAvailable) {
    (void)Output.Flush();
  }
  return nullptr;
}
} // namespace

void InitializeMemoryAccessTelemetry() {
  bool Expected = false;
  if (!SessionStarted.compare_exchange_strong(Expected, true, std::memory_order_acq_rel)) {
    return;
  }

  StopDrain.store(false, std::memory_order_release);
  const auto Stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  SpoolPath = Config::GetTelemetryDirectory() + fextl::fmt::format("memory-access.{}.tmp", Stamp);

  TotalWrittenEvents.store(0, std::memory_order_relaxed);
  TotalRetiredBufferDrops.store(0, std::memory_order_relaxed);
  TotalMissingGuestRIPEvents.store(0, std::memory_order_relaxed);
  TotalOutputLimitDrops.store(0, std::memory_order_relaxed);
  TotalWriteErrors.store(0, std::memory_order_relaxed);
  StartDrainThread(false);
}

void PauseMemoryAccessTelemetryForFork() {
  if (!SessionStarted.load(std::memory_order_acquire) || RecorderRegistryLockedForFork) {
    return;
  }

  PauseRequested.store(true, std::memory_order_release);
  StopDrain.store(true, std::memory_order_release);
  WaitForActiveMemoryAccessCallbacks();
  if (DrainThread.joinable()) {
    DrainThread.join();
  }

  // Hold the registry lock across fork so the child cannot inherit it in a
  // locked state owned by a vanished worker or guest-thread creator.
  RecorderMutex.lock();
  RecorderRegistryLockedForFork = true;
}

void ResumeMemoryAccessTelemetryAfterFork() {
  if (!SessionStarted.load(std::memory_order_acquire)) {
    return;
  }

  if (RecorderRegistryLockedForFork) {
    RecorderRegistryLockedForFork = false;
    RecorderMutex.unlock();
  }
  if (!DrainThread.joinable()) {
    StartDrainThread(true);
  }
}

void DisableMemoryAccessTelemetryAfterFork() {
  if (!SessionStarted.exchange(false, std::memory_order_acq_rel)) {
    return;
  }

  // The worker was joined and the registry lock was acquired by the forking
  // thread before fork. Release it in the child before returning to guest code.
  if (RecorderRegistryLockedForFork) {
    Recorders.clear();
    TotalRetiredBufferDrops.store(0, std::memory_order_relaxed);
    SpoolPath.clear();
    RecorderRegistryLockedForFork = false;
    RecorderMutex.unlock();
  }
}

void ShutdownMemoryAccessTelemetry(const fextl::string& ApplicationName) {
  if (!SessionStarted.exchange(false, std::memory_order_acq_rel)) {
    return;
  }

  PauseRequested.store(true, std::memory_order_release);
  StopDrain.store(true, std::memory_order_release);
  WaitForActiveMemoryAccessCallbacks();
  if (DrainThread.joinable()) {
    DrainThread.join();
  }

  const auto DataDirectory = Config::GetTelemetryDirectory();
  const auto Destination = DataDirectory + ApplicationName + ".memory-access.jsonl";
  const auto Backup = Destination + ".bck";
  (void)FHU::Filesystem::RenameFile(Destination, Backup);
  (void)FHU::Filesystem::RenameFile(SpoolPath, Destination);

  std::lock_guard Lock(RecorderMutex);
  Recorders.clear();
  SpoolPath.clear();
}

MemoryAccessRecorder* RegisterMemoryAccessThread(bool Is64BitGuest) {
  if (!SessionStarted.load(std::memory_order_acquire) || PauseRequested.load(std::memory_order_acquire)) {
    return nullptr;
  }

  auto Recorder = std::make_unique<MemoryAccessRecorder>(NextThreadID.fetch_add(1, std::memory_order_relaxed), Is64BitGuest);
  auto* RecorderPtr = Recorder.get();
  std::lock_guard Lock(RecorderMutex);
  if (!SessionStarted.load(std::memory_order_acquire) || PauseRequested.load(std::memory_order_acquire)) {
    return nullptr;
  }
  Recorders.push_back(std::move(Recorder));
  return RecorderPtr;
}

void RetireMemoryAccessThread(MemoryAccessRecorder* Recorder) noexcept {
  if (!Recorder) {
    return;
  }

  // Synchronize against drainer reclamation and session shutdown. If the
  // session already released its registry, do not dereference the stale
  // non-owning pointer stored in InternalThreadState.
  std::lock_guard Lock(RecorderMutex);
  if (!SessionStarted.load(std::memory_order_acquire)) {
    return;
  }

  const auto It = std::find_if(Recorders.begin(), Recorders.end(),
                               [Recorder](const auto& Owned) { return Owned.get() == Recorder; });
  if (It != Recorders.end()) {
    Recorder->Retired.store(true, std::memory_order_release);
  }
}

void RecordMemoryAccess(Core::CpuStateFrame* Frame, uint64_t GuestRIP, uint64_t GuestAddress,
                        uint32_t SizeAndDirection) noexcept {
  if (!SessionStarted.load(std::memory_order_acquire) || PauseRequested.load(std::memory_order_acquire) ||
      !Frame || !Frame->Thread) {
    return;
  }

  ActiveMemoryAccessCallbacks.fetch_add(1, std::memory_order_acq_rel);
  ActiveCallbackGuard CallbackGuard {ActiveMemoryAccessCallbacks};
  if (!SessionStarted.load(std::memory_order_acquire) || PauseRequested.load(std::memory_order_acquire)) {
    return;
  }

  auto* Recorder = Frame->Thread->AccessRecorder;
  if (!Recorder || Recorder->IsRetired()) {
    return;
  }

  const auto Size = static_cast<uint8_t>(SizeAndDirection & 0xFF);
  const bool IsWrite = (SizeAndDirection & (1U << 8)) != 0;
  const bool HasGuestRIP = (SizeAndDirection & (1U << 9)) != 0;
  if (Size != 1 && Size != 2 && Size != 4 && Size != 8) {
    return;
  }

  MemoryAccessEvent Event {
    .GuestRIP = GuestRIP,
    .GuestAddress = GuestAddress,
    .SizeBytes = Size,
    .Direction = IsWrite ? MemoryAccessDirection::Write : MemoryAccessDirection::Read,
    .Class = MemoryAccessClass::Scalar,
    .Flags = static_cast<uint8_t>(HasGuestRIP ? MEMORY_ACCESS_EVENT_HAS_GUEST_RIP : 0),
  };
  (void)Recorder->Events.TryPush(Event);
}
#endif
} // namespace FEXCore::Telemetry
