# FEX guest memory-access telemetry backend

**Status:** experimental scalar-GPR runtime prototype implemented: opt-in AArch64 JIT hooks, per-thread bounded SPSC collectors, and a separate JSONL session exporter. The four Catch2 telemetry test cases pass in the 48-test FEXCore API suite on the GitHub-hosted ARM64 runner. This validates the collector primitives, not telemetry-on guest execution, semantic equivalence, fault behavior, or performance.  
**Scope:** `HelaFaye/FEX` fork only.  
**Primary target:** FEX's AArch64 execution backend observing x86/x86-64 guest memory operations.  
**Out of scope:** native Windows ETW/PEBS/IBS collection, changes to upstream `FEX-Emu/FEX`, and claims that this backend measures physical DRAM or storage traffic.

## 1. Fork policy and provenance boundary

This work is permitted under the fork-local policy in the root `AGENTS.md` and `CONTRIBUTING.md`. AI-assisted work under that policy must remain in `HelaFaye/FEX`.

Do not submit AI-generated code, patches, or derivative contributions created under this fork-local permission to `FEX-Emu/FEX`. The upstream repository has its own independent contribution rules; the fork's policy does not grant an upstream exception. Preserve upstream copyright and license notices and record provenance for imported or adapted code.

## 2. Existing implementation facts

The following were inspected at the fork's starting revision `6fa382e582db374b49bcc3b348fbb125d098c602`:

- `FEXCore/include/FEXCore/Utils/Telemetry.h` defines the current `FEXCore::Telemetry` counter interface. It stores a fixed array of atomic 64-bit counters and exposes set/or/increment helpers.
- `FEXCore/Source/Utils/Telemetry.cpp` retains the named scalar `.telem` output and now starts/stops the separate memory-access session through the existing `Telemetry::Initialize()` / `Telemetry::Shutdown()` lifecycle when the opt-in config is enabled. `DisableTelemetry` and `FEX_DISABLE_TELEMETRY` remain respected.
- `FEXCore/Source/Interface/IR/PassManager.{h,cpp}` has a pass manager with named passes and a default pipeline. The default pipeline currently adds x87 stack optimization, dead flag calculation elimination, and register allocation (plus assertion-only validation).
- `FEXCore/include/FEXCore/Utils/TelemetryAccess.h` defines a 24-byte guest memory-access event, a fixed-capacity SPSC buffer, and a session-owned per-thread recorder. Each recorder has an 8,192-event ring; a failed non-blocking push increments its dropped-event counter. `FEXCore/unittests/APITests/TelemetryAccess.cpp` contains Catch2 tests for event metadata, FIFO order, slot reuse, overflow, SPSC concurrency, and rejection of retirement requests for unregistered recorder pointers. All four telemetry Catch2 cases passed in FEXCore API CI run [#50996432630](https://github.com/HelaFaye/FEX/actions/runs/50996432630); the complete FEXCore API suite passed 48/48.
- `FEXCore/Source/Interface/IR/IR.json` has explicit guest memory operations. Relevant families include:
  - `LoadMem`, `StoreMem`, `LoadMemPair`, `StoreMemPair`, `LoadMemTSO`, and `StoreMemTSO`;
  - masked vector load/store, gather loads, vector-element loads/stores, and the x87 SVE predicate-specialized load/store operations;
  - `MemCpy` and `MemSet` for repeated x86 string operations;
  - non-temporal vector loads/stores, `Pop` / `PopTwo`, atomics (CAS, pair CAS, swap and fetch operations), cache-line operations, and prefetch.
- `FEXCore/Source/Interface/Core/JIT/MemoryOps.cpp` lowers many of these IR operations into native AArch64 instructions. Its address helpers include `GenerateMemOperand` and `ApplyMemOperand`. Scalar, pair, TSO, masked/gather, vector, repeated-string, and special memory operations have distinct lowering paths. For example, `LoadMem` forms an `ExtendedMemOperand` from the guest base plus its offset/extension/scale, while `LoadMemTSO` has separate host-feature-dependent lowering paths.
- `FEXCore/Source/Interface/Core/JIT/MiscOps.cpp` demonstrates runtime helper calls from generated code. For example, `Print` pushes dynamic registers, spills static registers, performs an indirect call, then restores state. This is evidence of an available pattern, not proof that a per-access callback is cheap or safe in every memory-op lowering.
- `FEXCore/include/FEXCore/Core/CoreState.h` defines `CpuStateFrame::Thread`, which already links a generated-code frame to its `InternalThreadState`. This is a plausible route to per-emulated-thread collector state without adding a new guest-visible structure or process-global mutable collector. The same file's `JITPointers` also has a `TelemetryValueAddresses` array for existing counters; `FEXCore/Source/Interface/Core/CPUBackend.cpp` populates it with addresses of the existing global atomic counters. It must not be repurposed as a thread-buffer pointer array without a separate layout/API change.
- `FEXCore/Source/Interface/Core/Core.cpp` emits `_GuestOpcode(InstAddress - GuestRIP)` before translating each decoded instruction when extended debug info is requested or `CanHaveSideEffects` is true. In `OpcodeDispatcher.h`, `CanHaveSideEffects` returns true for instructions flagged `FLAGS_DEBUG_MEM_ACCESS`, instructions that alter RIP/block control flow, or operands that may address memory (GPR-direct, GPR-indirect, RIP-relative, SIB). This is the key marker-coverage path for data accesses; the first implementation must still add explicit coverage tests for implicit-memory instructions and every supported memory IR family.
- `FEXCore/Source/Interface/Core/Core.cpp::ContextImpl::CreateThread` registers a session-owned recorder when memory telemetry is enabled, before compiler/JIT initialization. `DestroyThread` retires the recorder before deleting the thread state; the session retains recorder storage so the exporter can drain queued events after guest-thread exit.
- The normal Linux guest-thread paths support the SPSC ownership model: `Source/Tools/LinuxEmulation/LinuxSyscalls/Syscalls/Thread.cpp::ThreadHandler` calls `CTX->ExecuteThread(Thread->Thread)` from the newly-created host thread, and the clone execution path likewise calls `ExecuteThread` on the host clone that owns the guest thread state. `ThreadManager::CreateThread` creates a distinct `InternalThreadState` for each guest thread. This is evidence that an individual guest thread is not normally executed concurrently by multiple host threads; the core API must still guard or document the ownership rule for external embedders and any debugger/signal re-entry cases.
- `Source/Tools/FEXInterpreter/FEXInterpreter.cpp` calls `FEXCore::Telemetry::Initialize()` before guest execution and `Shutdown(Program.ProgramName)` after Linux emulation thread teardown and parent-thread destruction.
- The Windows ARM64EC and WoW64 embedders now own the same process-level lifecycle. `Source/Windows/ARM64EC/Module.cpp::ProcessInit` and `Source/Windows/WOW64/Module.cpp::BTCpuProcessInit` initialize telemetry after loading the per-process FEX config and setting the application identity. Their process-termination callbacks first suspend all other guest threads; the second callback, after Wine's `NtTerminateProcess` syscall returns and before `LdrShutdownProcess`, calls `Telemetry::Shutdown(AppConfigName)` to drain and close the session. This matches the callback order in the pinned Valve Wine `dlls/ntdll/signal_arm64ec.c` and `dlls/wow64/process.c` sources used by GE-Proton.
- Other FEXCore embedders must call the telemetry initialize/shutdown API themselves; there is no automatic context-owned session. Embedders must stop or suspend all guest threads before shutdown; callback quiescence prevents new or in-flight JIT recorder callbacks from racing registry release, and retirement synchronizes with drainer reclamation. Normal Wine termination is covered by the process callbacks; external process kills or abnormal termination can still lose buffered events.
- `FEXCore/Source/Interface/Core/JIT/MiscOps.cpp::Op_GuestOpcode` updates the JIT emitter's current guest RIP from `Entry + GuestEntryOffset`; the scalar memory callbacks capture that value when the marker is valid. Marker coverage still requires synthetic instruction tests, especially for implicit-memory instructions, multi-block translations, and helper-expanded operations.

The current `.telem` counter file is not the shared access-profile format used by the repack/profile work. It must not be silently redefined as that format.

## 3. Goals and non-goals

### Goals

1. Observe guest x86/x86-64 memory operations executed by FEX's AArch64 backend.
2. Preserve guest virtual/effective addresses, direction, access width, operation class, and (where reliably available) guest instruction address.
3. Provide run-scoped opt-in collection with a low-overhead disabled path.
4. Separate complete operation accounting from sampled observations and explicitly report coverage and dropped events.
5. Keep the collector behind an adapter so a future exporter can feed the shared, backend-neutral access-profile schema without making FEX depend on `vicerpf` or `repack.upload`.
6. Preserve guest-visible architectural behavior, fault handling, ordering, and register state.

### Non-goals

- Reporting host physical addresses, physical DRAM transactions, cache hits/misses, or storage I/O.
- Treating each IR node as exactly one hardware memory transaction.
- Replacing QEMU TCG plugin instrumentation. QEMU remains a separately useful backend and test/reference source.
- Implementing Windows-native collection. That work is owned separately.
- Automatically mapping an access profile to an archive, warming data, prefetching, or repacking.

## 4. Proposed architecture

Use four layers:

1. **FEX execution adapter:** hooks the AArch64 JIT memory-operation lowering and reports guest access events.
2. **Per-emulated-thread collector:** accepts fixed-size events into the bounded `SPSCEventBuffer<MemoryAccessEvent, Capacity>` primitive or a per-thread aggregate table. The JIT-side producer must never allocate, block, retry a full buffer, perform filesystem I/O, or format strings. The source execution paths inspected in `ThreadHandler` and the clone path run each guest thread state from its owning host thread, supporting one producer per `InternalThreadState`. Retain this as a runtime invariant and validate it for external FEXCore embedders and callback re-entry; otherwise use a bounded MPSC design.
3. **Run/session aggregator:** drains thread buffers outside translated guest execution, merges counters/ranges, and accounts for overflow/dropped events.
4. **Exporter adapter:** converts FEX events to the shared profile schema. Exporting must be separate from collection and must not change FEX's current `.telem` compatibility semantics.

### Session and thread lifetime

Use the existing telemetry initialization/shutdown path as the first interpreter integration point, but keep access-profile output separate from the `.telem` writer.

- Session initialization occurs before guest threads execute. The session owns recorder objects in a registry; each `InternalThreadState` holds a non-owning recorder handle associated with `CpuStateFrame::Thread`. Each ring is fixed-capacity. The drainer now reclaims a recorder after its guest thread has retired and its queue has been drained, preserving its dropped-event count first. The number of simultaneously active recorders still has no explicit thread-count cap.
- Register a recorder during `ContextImpl::CreateThread` and retire it during `DestroyThread`. A retired recorder must remain owned by the session until its events have been drained/exported; freeing it with `InternalThreadState` would lose events from threads that exit before the application.
- The hot JIT path writes only to its own thread recorder. Registration, retirement, draining, aggregation and file I/O occur outside translated guest execution. Do not use `JITPointers::TelemetryValueAddresses` for recorder handles; it currently points to global atomic counters.
- In the `FEXInterpreter` path, finalize the access-profile session from the telemetry shutdown path after `SyscallHandler`/thread teardown has completed. Preserve the current `.telem` output and ordering until any lifecycle change has a dedicated regression test.
- Support non-interpreter FEXCore clients explicitly. Either expose a session API whose owner controls `Initialize`/`Shutdown`, or attach the session to `ContextImpl` with deterministic construction/destruction. Do not silently depend on the FEXInterpreter executable's lifetime.
- Handle fork semantics, cancellation, abnormal process termination, and partial reports explicitly. The first implementation may document that abrupt process termination can lose buffered events, but it must not claim a complete report after an unclean shutdown.


The event contract should include at least:

- run/session ID and emulated-thread ID;
- backend = `fex-aarch64-jit`;
- host ISA = AArch64 and guest ISA = x86 or x86-64;
- address space = guest virtual/effective address (never host pointer);
- operation direction = read, write, read-write/atomic, or prefetch;
- guest address, byte width or lane/range description;
- operation class (scalar, pair, vector, masked, gather, repeated-string, atomic, cache-maintenance);
- guest RIP when the frontend/IR provenance can provide it reliably;
- precision and success/fault semantics;
- collection mode, coverage flags, and dropped-event counters.

Do not emit host pointers, register contents, loaded values, or application data in the profile by default.

## 5. Instrumentation placement

### Implemented first prototype

Prototype the instrumentation in the AArch64 JIT's memory-operation code-generation handlers, not by rewriting arbitrary memory operations in a generic IR optimization pass.

Reasons:

- The `DEF_OP(...)` handlers in `MemoryOps.cpp` already know the access width and operation family.
- The backend can calculate or materialize the effective guest address adjacent to the actual generated access.
- Instrumentation can be placed after the guest access to record a completed operation. If the guest access faults before the post-access hook, no success event is emitted.
- A generic pass that injects side-effecting IR needs careful ordering relative to optimization and register allocation and would still need a backend runtime-call implementation.

A prototype should reuse the JIT's established state-preservation and indirect-call conventions, but must measure their cost. The existing guest-RIP marker can be consumed during `EmitJITCode` to attach an instruction address at code-generation time; do not add a runtime stack walk or guess RIP from the memory address. Do not add a helper call to every guest memory operation by default. The feature must be run-scoped and opt-in.

### Address correctness

The callback must receive the guest linear/effective address represented by the IR operands. For the Linux host execution model currently inspected, this address is numerically the same as the host virtual address because guest mappings are placed directly at guest VAs. Do not make that universal for other FEX host backends. FEX's `AddressMode` contains base, index, displacement, scale, segment and guest address size. `LoadEffectiveAddress` applies base/displacement/index calculation, wraps/truncates to `AddrSize` where needed (including 16-bit address-size cases), and appends the segment base after that calculation. Preserve this precise order; do not mask the final address after adding the segment base.

**Linux mapping evidence:** `Source/Tools/LinuxEmulation/LinuxSyscalls/LinuxAllocator.cpp::MemAllocator32Bit::Mmap` maps 32-bit guest ranges at their guest virtual addresses (including fixed placement through `mmap`); `MemAllocatorPassThrough::Mmap` passes the guest-supplied address to `mmap` and returns the resulting host address directly. Therefore, for the current Linux FEX execution model, a guest linear address is also the host virtual address of that guest mapping. There is no additional universal `MemBase + guest_va` adjustment in the scalar memory handlers. The JIT contains a comment `X1 = MemBase`, but no corresponding address-base addition was found in `LoadMem` / `StoreMem` lowering or the address builder. Do not infer a base adjustment from that comment; other host backends must declare and validate their own mapping model.

The JIT memory IR may have an additional offset SSA value with `SXTX`, `UXTW`, or `SXTW` extension and a scale. For initial Linux scalar instrumentation, the reported address is the resulting guest linear address after applying that offset exactly as `GenerateMemOperand` / `ApplyMemOperand` would; on the currently inspected Linux memory model this is also the host virtual address. It is not sufficient to record `Op->Addr` alone when the offset is non-invalid. Pair, gather, masked, vector, repeated-string and atomic operations need their own address/lane/range semantics.

Inspect each lowering's exact address-generation sequence before reusing a temporary register or computing an address for telemetry. Do not infer correctness merely from the presence of `Op->Addr`: some operations have an additional offset, lane index, or per-iteration address. Custom IR handlers also need explicit marker/address provenance before being included in coverage.

### Success and fault semantics

Prefer post-access emission for a completed guest-operation event. An event emitted before the actual load/store represents an attempted access and must use a different event status.

For a lowering that expands one IR operation into multiple host memory instructions, define the event's atomicity/granularity explicitly. A single callback after all sub-accesses means “the IR-level operation completed”; it does not claim that each sub-access was individually observed. If partial completion is guest-visible or required for fault analysis, instrument the sub-accesses separately and report their order/partial status.

Callbacks must not swallow, reorder, or change guest faults. The fault/signal path must not be made dependent on a collector lock, allocation, or filesystem operation.

## 6. Coverage plan

Implement coverage in deliberate stages. Each stage must publish an explicit supported/unsupported capability list.

| Stage | Candidate operations | Semantics |
|---|---|---|
| A — scalar baseline | `LoadMem`, `StoreMem`, `LoadMemTSO`, `StoreMemTSO` | One completed scalar/vector IR operation event, with its declared width. Validate GPR and FPR variants separately. |
| B — paired and element operations | `LoadMemPair`, `StoreMemPair`, `VLoadVectorElement`, `VStoreVectorElement`, non-temporal vector operations | Pair operations may report one combined range only where the lowering guarantees contiguous access and full completion; otherwise report constituent ranges. |
| C — masks and gathers | `VLoadVectorMasked`, `VStoreVectorMasked`, `VLoadVectorGatherMasked`, `VLoadVectorGatherMaskedQPS`, x87 SVE predicate-specialized operations | Report active lanes / element addresses. A single min-to-max range is not valid for sparse gathers or masks. |
| D — repeated and atomic | `MemCpy`, `MemSet`, `Pop`, `PopTwo`, CAS/pair-CAS, atomic swap/fetch operations | Report repeated-string accesses as ranges plus direction/count or individual elements; represent RMW/atomic as read-write operations. Verify each opcode lowering, including helpers/fallbacks. |
| E — auxiliary semantics | prefetch, cache-line maintenance and other memory-affecting IR operations | Separate these from ordinary loads/stores; don't count prefetch as a completed data read or cache maintenance as a data write. |

`LoadContext` / `StoreContext` and register spill/fill operations access FEX's own CPU/JIT state and are not guest application memory events. They must not be counted as guest memory accesses.

Stage A is partially implemented for GPR scalar operations only. Stages B–E remain planned and are not represented in the current capability report.

## 7. Collection modes and performance

The current implementation supports two modes:

- **Disabled:** default; no per-access callback or per-access serialization.
- **Detailed:** one bounded event per supported completed scalar GPR IR operation, including guest address, width, direction, thread ID, and guest RIP when marker provenance is valid.

Aggregate counters/buckets and hardware sampling are not implemented in this FEX adapter.

Detailed mode may incur substantial overhead. It should be measured against a no-telemetry baseline with representative scalar, vector, gather, and memory-copy workloads. A full helper call and register spill around every access is not assumed acceptable for normal use.

Use fixed-capacity per-thread buffers or another demonstrated non-blocking design. The initial `SPSCEventBuffer` is bounded and non-blocking; a full `TryPush` increments the dropped-event counter and returns immediately. The JIT producer must not spin/retry, because that would turn dropped events into unbounded hot-path work. Before use, enforce its single-producer/single-consumer ownership assumptions at the core API boundary. On overflow, continue guest execution; the collector must never block or fail the guest because telemetry storage is full.

## 8. Required validation

1. **Collector unit tests:** Catch2 tests have been added for event metadata, FIFO behavior, slot reuse, overflow accounting, SPSC concurrency, and rejection of unregistered retirement pointers, and passed in the exact-head ARM64 FEXCore API suite. Additional tests are still needed for actual registry reclamation, callback quiescence under shutdown/fork, session startup/shutdown, fork pause/resume, output caps, write failures, and per-thread isolation.
2. **Synthetic guest tests:** known-address loads/stores at each supported width; TSO operations; pair accesses; page-boundary accesses; protected/unmapped pages; read-modify-write; atomics; active/inactive masked lanes; sparse gathers; repeated forward/backward string operations.
3. **Semantic equivalence:** run every fixture with telemetry disabled and enabled and compare guest-visible registers, memory, exit status, and fault behavior.
4. **Coverage accounting:** fixtures assert exact counts/ranges for supported cases and assert explicit unsupported coverage flags for excluded cases.
5. **Performance:** benchmark disabled, aggregate, and detailed modes separately. Report overhead by workload and do not merge an always-on per-access callback without an agreed budget.
6. **Cross-check:** where practical, compare a small deterministic guest fixture against QEMU TCG plugin memory observations. Differences must be explained by event granularity, faults, masks, or backend coverage—not hidden by rounding.
7. **CI:** use the existing AArch64-host build/test matrix where available, plus emulator-hosted or QEMU guest fixtures. QEMU is a validation environment as well as an independent collection backend; it is not a substitute for validating FEX's own generated AArch64 code.

**Completed native ARM64 validation (2026-12-22):** exact-source build/test run [#50996432630](https://github.com/HelaFaye/FEX/actions/runs/50996432630) compiled FEX, installed a target-rooted `/usr` tree, and passed `api_tests`, all 48 `fexcore_apitests` (including the four telemetry cases), 274 emitter tests, 14 thunkgen tests, and 7,707 ASM tests. It published the immutable ARMv8.0-A+CRC artifact for source commit `6ef390c4948a4ecc616bf3dd8a35b85de4bb9216`; the embedded manifest declares telemetry default-off and records the runner, CPU baseline, recursive submodule revisions, license hashes, and test scope. RootFS-dependent `gcc_target`, `fex_linux`, `posix`, `gvisor`, and `struct_verifier` suites were not run. The standard self-hosted ARMv8.0/8.2/9.0 matrix remains disabled because this fork has no matching self-hosted runners.

**Current native ARM64 and Windows integration validation (2026-12-27):** FEX PR #3 workflow run [#52143697112](https://github.com/HelaFaye/FEX/actions/runs/52143697112) built and installed the ARMv9 native FEX tree and passed GCC64/GCC32 target tests, API tests, FEXCore API tests, ARM emitter tests, FEX Linux tests, thunkgen tests, ASM tests, POSIX tests, GVisor tests, and struct-verifier tests. The optional GL no-thunks and GL thunks groups were skipped by their job gates. The VexRock ARMv8.0 host-runtime build/test/package/upload job in that same run passed. Separate MinGW ARM64EC and WoW64 DLL cross-builds passed in run [#52143697023](https://github.com/HelaFaye/FEX/actions/runs/52143697023). These results verify the builds and named tests only; the dependent GE-Proton ARM64 package and telemetry-on ARM64EC guest smoke are still running and no Windows guest JSONL output has yet been verified.

**Downstream artifact validation:** VexRock PR #19 run [#51003096887](https://github.com/HelaFaye/VexRock/actions/runs/51003096887) consumed the exact locked FEX artifact at that source SHA. Its ARM64 job passed artifact fetch/validation/install, a real x86-64 Linux guest smoke, Wine startup, Wine's built-in Windows PE `cmd.exe` smoke, and the OpenEra CLI `--help` smoke under FEX + Wine. This is hosted-runner integration evidence; it is not physical Orange Pi/MI50, Proton, Direct3D 12, game, or performance qualification.

No CI fixture should require proprietary game files or upload real user profiles.

## 9. Open validation and engineering questions

- Keep the process-level session lifecycle explicit for every FEXCore embedder. The standalone interpreter and the Wine ARM64EC/WoW64 process callbacks are covered; any additional embedder must initialize after loading its process config and shut down only after guest execution has stopped. Prove that a recorder cannot outlive its session and that retired-thread buffers remain exportable after `InternalThreadState` destruction.
- Confirm collector publication and lifetime through `CpuStateFrame::Thread` / `InternalThreadState`; account for nested host callbacks, guest-thread handoff, thread teardown, signal/fault re-entry, fork, and abnormal process shutdown. Do not add collector state to a guest-ABI-visible structure.
- Verify the JIT's effective guest-address formation for each operation family, including segment bases and 32-bit address-size wrapping.
- Validate the proven `GuestOpcode` marker coverage and emission-order mapping for all targeted memory families, including implicit-memory instructions, REP/string expansions, gathers, and internally generated multi-block instructions. Only mark RIP as exact where a marker is present and its scope is verified; otherwise emit unknown provenance.
- Choose and benchmark a helper-call ABI that preserves all live GPR/FPR state and interacts correctly with signal delivery and code-cache generation.
- Establish how code-cache serialization/versioning interacts with telemetry-enabled JIT blocks. Telemetry hooks must not be omitted when loading cached code or duplicated across cache transitions.
- Decide whether aggregate mode should use per-thread fixed buckets, compact range records, or both.
- Establish what event granularity the shared profile v2 accepts for vector, repeated, and partial-fault operations.

## 10. Implemented scope and next stages

The current prototype is opt-in and default-off through `EnableMemoryAccessTelemetry`. It instruments only GPR-class `LoadMem`, `StoreMem`, `LoadMemTSO`, and `StoreMemTSO` operations of 1, 2, 4, or 8 bytes. The effective guest address is materialized before the access using the same semantics as the generated memory operand: inline constants are byte displacements, while register offsets apply the IR-selected sign/zero extension and scale; the event is emitted after the load/store, so a faulting access does not produce a completed-operation event. Guest RIP is attached from the most recent valid `GuestOpcode` marker.

The callback preserves the JIT's dynamic/static GPR and FPR state using the existing emitter spill/fill conventions. Because only `TMP4` is guaranteed to survive those spill helpers, the guest address is saved there and the other callback arguments are reconstructed afterward. On ARM64EC, the four JIT arguments are then explicitly moved from x10–x13 into AAPCS argument registers x0–x3. The AArch64 callback path was compiled in the native ARM64 build. The Windows-side FEX DLLs, including the ARM64EC-specific argument-move branch and WoW64 module, have now both passed their MinGW cross-builds on GitHub-hosted ARM64 runners in FEX PR #3 run [#52143697023](https://github.com/HelaFaye/FEX/actions/runs/52143697023). This is compile evidence only; no telemetry-on guest execution test has been run.

A session drainer consumes one 8,192-event ring per guest thread and writes a separate `*.memory-access.jsonl` file. The spool/export path currently caps output at 512 MiB and reports queue overflow, output-limit drops, missing guest RIPs, and write errors in its summary when output remains writable. The event format is FEX-specific JSONL v1, not the shared cross-backend access-profile schema and not a change to `.telem`.

Not yet implemented or qualified: FPR scalar operations, pair/vector/masked/gather/repeated/atomic/prefetch/cache-maintenance operations, aggregate mode, sampling, synthetic guest fixtures, telemetry-on/off semantic equivalence, fault tests, benchmarks, and cross-checks against QEMU. The drainer now reclaims drained retired recorders, limiting retained ring memory during thread churn. A callback-quiescence counter gates new callbacks during shutdown/fork and waits for in-flight callbacks to finish before registry release; recorder retirement is synchronized with drainer reclamation and shutdown. There is still no explicit cap on simultaneously active recorders. The standalone `FEXInterpreter` and the Wine ARM64EC/WoW64 embedders explicitly own the process-level `Telemetry::Initialize()` / `Shutdown()` lifecycle; any other FEXCore embedder must do the same. The Wine process callbacks flush on normal process termination after guest threads are suspended. The native ARM64 build and selected unit-test suites now pass, but guest-level telemetry validation remains outstanding; keep this as an experimental backend.
