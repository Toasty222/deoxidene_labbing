# Architecture

This document records what deoxidene is built on, why, and what has been measured. Each decision is tagged:

- **Tested**: implemented and covered by a CTest case, run on Linux with GCC.
- **Measured**: a number or a build result from this repository's tooling, with the spike sources under `docs/spikes/`.
- **Checked**: a fact confirmed from an upstream release page or the vendor's documentation, not yet built here.
- **Planned**: decided, not implemented.

## Principles

1. **One core language, one toolchain story.** The core is C++23. Each supported OS needs only CMake 3.25+, Ninja and a C++23 compiler.
2. **Predictable native work.** Prepare buffers before the measured native update. The optional scripting phase can allocate and run garbage collection on the frame thread.
3. **Native where it matters, scripted where users extend.** Performance code is native and can be reloaded while the app runs. User-facing logic runs in an embedded interpreter.
4. **The host owns the data, the code is replaceable.** State lives in host-owned memory. Plugins and scripts receive views and handles, never ownership.

## Decisions at a glance

| Area | Decision | Status | Evidence |
| --- | --- | --- | --- |
| Core language | C++23 | Tested | CI passes on Linux (x64, arm64), Windows (x64, arm64 MSVC), and macOS (Intel, arm64 with QuickJS) |
| Core dependencies | `std` plus vendored `third_party/tl/expected.hpp` as fallback | Measured | Committed `34a7981` |
| Toolchain for cross builds | `zig c++` (zig 0.14.1) | Measured | Hello program builds and links for Windows x86-64, macOS arm64, Linux x86-64 and aarch64; not run |
| Hot reload | Versioned native plugin libraries, reloaded at frame boundaries | Tested on Linux | `hot_reload` and `host_smoke` in CTest |
| Scripting | Optional QuickJS-NG v0.19.0 | Tested on Linux | `host_smoke` and `script_counter` with the `quickjs` preset |
| Graphics | Optional SDL3 window, wgpu-native, WGSL render & compute hot reload | Tested on Linux | `webgpu_pixels`, `webgpu_reload` and `webgpu_compute` verify render output, storage buffer readback, replacement, rollback and recovery. The window test exercises resize and Escape. |
| Parallel work | `JobSystem`: fixed worker pool, `parallel_for` with the caller taking part | Tested; speedup measured | Compute-bound kernel, 1M elements: 7.35x on 16 hardware threads, identical output |
| Memory | `Arena` (frame-scoped bump allocation) and `Pool<T>` (persistent slots); spans across boundaries | Tested | Zero-copy buffer sharing with QuickJS measured. CTest checks the simulated frame allocation budget. |

## Runtime lifecycle

`host/runtime.cpp` owns the state, native loader, optional script engine, optional window and cumulative timing statistics. The command-line driver owns argument parsing, output, the stop signal and frame pacing.

1. **Initialize.** From `stopped`, `initialize` resets state and timing counters, starts the native build worker and enters `waiting`. Repeated initialization fails. Polls before the first valid plugin arrives advance neither the frame count nor timing samples.
2. **Reload.** At the start of each `update`, the frame thread processes window events if enabled. A close request returns before advancing the simulation. The thread then checks for a prepared module without waiting on the worker. A successful handoff enters `running`. Rejected replacements preserve the previous generation.
3. **Update.** Advance the frame number once, invoke the native callback and use the remaining frame time for optional script work. The runtime records elapsed time using a steady clock. Console output, pacing sleep and background compilation fall outside the measured interval.
4. **Render.** Windowed runs send the final total to the renderer. A skipped presentation preserves the update. A fatal graphics error returns `LifecycleError::graphics`. Render timings include surface acquisition and presentation waits on the host thread.
5. **Shut down.** `shutdown` releases JavaScript views, joins the build worker, releases modules and tears down the graphics resources before closing the window. An in-progress compiler invocation can delay shutdown. State and statistics remain readable until the next initialization. Repeated shutdown is harmless. Updates while stopped return `LifecycleError::stopped`.

## Execution tiers

### Tier 0: native plugins (performance code and HMR)

Hot code is compiled into a shared library (`.so`, `.dylib` or `.dll`). The host loads it, calls its entry points through a C struct table, and reloads it when the source changes. Plugins run at native speed, with no runtime and no GC.

This is the compile-on-change route to JIT-like iteration. It gives the edit-and-run cycle a JIT provides, without an in-process compiler backend. Measured numbers are in *Hot reload pipeline*.

### Tier 1: QuickJS-NG (user scripts, gameplay logic, configuration)

QuickJS-NG is a maintained fork of QuickJS. It is an interpreter that implements ES2023, with no JIT. It is chosen over LuaJIT, Lua 5.4 and V8 for these reasons:

- Its C API builds as a C library. The GCC host build gives a static library of 1,465,350 bytes. Cross builds were not measured.
- It wraps host memory in a JavaScript `ArrayBuffer` and `Uint8Array` without copying. **Measured:** JS writes and host writes land at the same address, with no mismatches over 64 bytes.
- Startup is about 0.1 ms per runtime. **Measured:** 94 to 106 µs for a new runtime and context.
- A native function call from JS costs about 23 to 27 ns over an equivalent JS loop. **Measured** on a noisy host (load average 6 to 10 on 12 cores), two runs.

Lua 5.4 is smaller and a fine interpreter, but it has no typed arrays. Zero-copy buffer sharing would need a userdata layer. That is why QuickJS was chosen. Lua 5.4 was not measured.

#### Counter script contract

The `quickjs` preset enables `DEOXIDENE_ENABLE_QUICKJS`. Only the host runtime and related tests link the interpreter. The core headers and native presets remain independent of it.

- **Order and lifetime.** On each active frame the host advances the frame number, invokes the native plugin, then calls `update(total, frame)` on the same thread. The one-element `BigInt64Array` borrows exactly the eight bytes of `DeoxState::total` with no reallocator. The frame is a BigInt value. The host keeps the state at a stable address until both script engines are destroyed.
- **Postconditions.** A successful update returns `undefined`, leaves no queued JavaScript jobs, keeps the buffer attached and leaves the total between −(2⁶²−1) and 2⁶²−1 inclusive. The bound leaves room for native increments and signed step reporting in the demo.
- **Replacement.** Every 100 ms the host checks the script timestamp. An edit gets a fresh runtime. Only a successful first update replaces the active script. On failure the host restores the post-native total and runs the previous script once if time remains. When a candidate exhausts the budget, the old script resumes on the next frame. An active script that fails or times out loses its writes and is disabled until a new edit. Script globals reset on replacement. The shared total persists.
- **Budgets.** Each engine has an 8 MiB heap limit. The source limit is 1 MiB. The deadline is the earlier of the end of the 16,667 µs frame and the script phase start plus its budget (10,000 µs by default). File reads, initialization, trial execution and fallback share that deadline. A native overrun skips scripting. The interpreter polls for interruptions and the host checks again after the callback before accepting its writes. This cannot guarantee frame time. File I/O, built-ins, teardown and garbage collection can stall the host. Use trusted local scripts only.

### Tier 2: GPU compute and graphics (WebGPU)

WebGPU is one API over Vulkan, Metal and Direct3D 12. Shaders are written in WGSL. The `webgpu.h` C API is reached through **wgpu-native**.

The `webgpu` and `webgpu-js` presets enable `DEOXIDENE_ENABLE_WEBGPU`. CMake finds SDL3 3.2+ and verifies the platform archive for [wgpu-native v29.0.1.1](https://github.com/gfx-rs/wgpu-native/releases/tag/v29.0.1.1) against a pinned SHA-256 digest. The default presets retain their existing dependencies.

With `--window`, initialization creates an SDL window, selects an adapter compatible with its surface, and initializes a Dear ImGui v1.93.1 controls sidebar docked on the right (`Tab`/`H` to toggle, resizing the render viewport so nothing overlaps) rendered in a second `Load` pass over the same swapchain texture. The host owns a fixed 64-byte uniform buffer (`@group(0) @binding(0)`), a triple-buffered ring of uniform staging buffers copied into it before each draw, a pair of 1,024-byte ping-pong storage buffers (64 `vec4f` particles; compute reads `@binding(1)` and writes `@binding(2)`, render reads the latest output at `@binding(1)`), and fallback pipelines. Each draw updates the next staging slot with pixel dimensions, rotation, the target's sRGB flag, elapsed seconds (`time`), the clamped combined C++/JS counter step (`delta`), pointer coordinates (`pointer`), and the live slider/dial parameters (`look`, `petals`, `twist`, `speed`, `hue`, `orbit_radius`, `orbit_speed`, `follow`), dispatches the compute pass, and then renders using the freshly written storage buffer with zero CPU copy. Every 720 counter units produce a full turn. Pressing `R` reseeds both ping-pong buffers to the initial ring.

Every 100 ms, `poll_shaders` reads `shaders/triangle.wgsl` and `shaders/compute.wgsl` (UTF-8, up to 1 MiB) and compares file contents so atomic saves and rapid edits trigger a reload. Candidate shader modules and pipelines compile inside WebGPU validation error scopes before swapping; failures keep the active generation running until a valid edit is saved. `webgpu_pixels` verifies totals 0 and 360 offscreen, `webgpu_reload` covers render replacement, `scene.time`, `scene.delta`, `scene.pointer`, syntax errors, incompatible bindings, missing entry points, empty/missing files and recovery, and `webgpu_compute` verifies staging ring rotation, ping-pong state persistence, reset, reload, rollback and recovery.

The host reconfigures the surface when the pixel size changes, skips minimized windows and acquisition timeouts, and recreates a lost surface. Device loss ends the run.

Rust is present only as a prebuilt binary in this tier. It is not a build dependency.

## Choices we rejected

| Option | Reason |
| --- | --- |
| Mojo as the core or a first-class language | **Checked:** Mojo runs natively on Linux and macOS. Windows is reachable only through WSL, with native Windows still in progress. The compiler was open-sourced in August 2026, but outside compiler contributions are not accepted yet. A required native Windows build would fail. Revisit when native Windows ships. |
| Go for lifecycle and orchestration | A second runtime with its own garbage collector and scheduler in the same process. Calls into C++ go through cgo. This conflicts with predictable frames. |
| Rust for lifecycle and orchestration | Strong, but a second toolchain with slower builds, and the same FFI boundary as C++. The orchestration needs here are a job graph and state machines, which C++ covers without a boundary. Rust stays as a prebuilt library in Tier 2 only. |
| Zig as the implementation language | **Checked:** Zig 0.16.0 is the latest stable release, with breaking changes in each version and no 1.0 date. Zig is used as the toolchain now, and reconsidered at 1.0. |
| LuaJIT | **Checked:** arm64 Windows support exists upstream but is not in a release. Building it is also fiddly on Windows. |
| V8 or JavaScriptCore | Large builds and binary sizes, and their JIT is not needed for the plugin model above. |
| LLVM ORC as an in-process JIT | A heavy dependency. Compile-on-change with `zig c++` gives the iteration speed without it. |
| WebAssembly runtimes (wasmtime, wasm3) | Good as a sandbox for untrusted plugins. Deferred: wasmtime is large and Rust-built. Revisit when plugins come from outside the team. |

## Hot reload pipeline

1. **Watch.** A dedicated `std::jthread` polls the modification time of `plugins/counter.cpp` every 100 ms while idle. It discards a candidate if another edit arrives during the build.
2. **Build.** The worker invokes CMake for the plugin target in the current build tree. Compiler diagnostics go to the terminal. The existing `parallel_for` waits for a batch to finish, so the host uses a separate worker for compilation.
3. **Load.** The worker copies the module to a process- and generation-specific filename and loads it with `dlopen` or `LoadLibraryW`. It validates the exported `deox_plugin_api` function, API pointer, ABI version and update callback before publishing the candidate.
4. **Swap.** The frame thread tries to lock the exchange slot between updates. If it is busy, the active plugin continues. On success, the worker receives the retired module for unloading and file removal. A failed build or rejected module leaves the current callback in place.
5. **Preserve state.** The runtime owns `DeoxState` for the entire run. Plugins borrow it only during `update` and must finish all work before returning. Bump `kDeoxAbi` for layout or signature changes and restart the host. State migration is outside this first version.

The development host assumes trusted plugins. Loading a native library may execute its initializers before the ABI check. The frame allocation test measures a separate simulation. Watching, building and loading modules may allocate on the worker.

**Measured** (Linux x86-64, spike in `docs/spikes/hmr/`, zig 0.14.1, plugin compiled with `-O1`):

| Step | Run 1 | Run 2 (committed spike) |
| --- | --- | --- |
| Cold build of the plugin | 162.1 ms | 126.2 ms |
| Rebuild after an edit (three edits) | 145.6, 162.5, 153.7 ms | 129.6, 126.4, 141.4 ms |
| Load and bind of the new generation | 0.09 to 0.13 ms | 0.10 to 0.14 ms |
| Edit to live code (three edits) | 146.0, 173.2, 164.4 ms | 129.9, 149.0, 141.8 ms |

The frame count check matched the expected total (7497) in both runs, so each reload took effect on the very next frame.

Also **measured:** the system `g++` builds the same plugin in 0.07 to 0.21 s. zig is no faster for the development loop, so the development loop uses the project's own compiler. zig is the cross-target tool.

The historical spike built on the frame thread. Its timings describe that prototype. The current host moves compilation to a worker and continues updating while a new module builds.

## Memory model

- **Arena (`arena.hpp`, tested).** The arena reserves one block at construction. `allocate<T>(n)` bumps an aligned offset and value-initializes the objects. A zero count returns an empty span without consuming space. A request that would exceed the remaining capacity or overflow the byte count returns `kExhausted` and leaves the offset unchanged. `reset()` rewinds to the start of the same block for the next frame. The arena requires trivially destructible `T` with alignment up to `alignof(std::max_align_t)`. It uses `std::pmr::monotonic_buffer_resource` with a null upstream.
- **Pool (`pool.hpp`, tested).** Each successful `acquire()` pairs a preallocated slot index with a fresh 64-bit generation. Zero marks a free slot. Acquisition returns `std::nullopt` when full and terminates if the generation counter wraps. A successful `release(handle)` invalidates the handle immediately while retaining the slot's contents. Duplicate, stale and out-of-range releases return `PoolError::kInvalidHandle` without changing the free list.
- **Pool lifetime.** Use a handle only with its originating pool. Different pools may issue identical handles. For invalid handles, `get(handle)` returns `nullptr` and `operator[]` terminates. Borrowed pointers and references expire on release. Callers must synchronize access to the pool.
- **Borrowed views.** The plugin borrows a state pointer during its update. JavaScript sees a view of the total as described in the [counter script contract](#counter-script-contract). Neither tier owns the state.
- **Staging for GPU (tested).** Uniform uploads cycle through a triple-buffered ring of preallocated staging buffers (`Gpu::kStagingSlots = 3`), copied to the device uniform buffer before each frame's compute and render passes.
- **Allocation budget (tested).** After one warm-up frame, `frame_budget` checks 300 frames individually. Each uses arena scratch space, a recycled vector from the pool and a synchronous `parallel_for`. The test snapshots a process-wide atomic counter before and after each update, so worker allocations also count. Any global C++ allocation during an update fails the test. The companion probe injects one allocation to check detection. Replacement allocation functions are linked only into `deoxidene_frame_budget`. Direct `malloc` and custom allocators that bypass global `operator new` are outside the measurement.

## Parallelism

- **Job system (`jobs.hpp`, tested).** `JobSystem` starts `default_workers()` threads (`available_cpus()` minus one). On Linux, `available_cpus()` reads `sched_getaffinity` and caps to `std::thread::hardware_concurrency()` so pinned processes do not oversubscribe cores. `parallel_for(count, chunk, body)` splits `[0, count)` into chunks that the workers and the calling thread claim with an atomic counter. The call returns when every chunk is done. A batch lives on the caller's stack, so a call allocates nothing. Calls are serialized by a mutex, a body must be const-callable and must not throw, and a body cannot call `parallel_for`. A `count` that fits in one chunk, or a system with zero workers, runs inline on the caller.
- **Measured:** `deoxidene_bench` runs a 16-round `sqrt` kernel over 1M elements. Serial takes 38.3 ms; `parallel_for` with 15 workers and the caller takes 5.2 ms, a 7.35x speedup, and the two outputs are equal element by element. These numbers are from one run on a host with 12 usable CPUs (see the risks below).
- **Not built yet.** Work-stealing (added only if profiling shows the shared queue is the bottleneck), and a fork-join graph per frame where tasks depend on each other.
- **SIMD (planned).** Start with the compiler's auto-vectorization over structure-of-arrays layouts, which needs no dependency. Google Highway is the candidate for hand-written kernels, as an opt-in module. Not yet evaluated here.
- **Serial and parallel sharing.** Both use the same spans and arenas, so a job reads and writes the buffer that the serial code produced, without a copy.
- **GPU sharing (planned).** Compute and graphics will read the same staging and storage buffers through WebGPU.
- **Cluster work.** Not in the core. An optional MPI module is the path if it is needed.

## Repository layout (target)

```
include/deoxidene/   core headers: Result, NotNull, SmallVec, parse, Arena, Pool, JobSystem
cmake/               package config for find_package(deoxidene)
third_party/tl/      vendored tl::expected (CC0), fallback only
tests/               CTest suite
bench/               benchmarks
examples/hello/      smallest program
host/                runtime, plugin ABI, reload worker, scripting and graphics
shaders/             WGSL for the counter demo
plugins/             editable native counter plugin
docs/                this document and the spike sources under docs/spikes/
scripts/             convenience wrappers around the CMake presets
scripts/js/          optional JavaScript counter
skill/deoxidene/     agent instructions
```

## What is verified and what is not

Verified on Linux x86-64 (GCC 15.2):

- The presets `debug`, `release`, `asan-ubsan` and `native-perf` configure, build and pass CTest. The debug suite also passed 300 repeated runs and the ASan+UBSan suite passed 100.
- The clang-tidy gate passes on `include/deoxidene/*.hpp` with warnings as errors (clang-tidy 23.1.4).
- `cmake --install` into a prefix, then an external project with `find_package(deoxidene CONFIG REQUIRED)` builds and runs against the installed headers.
- The tests compile with zig 0.14.1 (libc++) for x86-64 Windows (MinGW), aarch64 macOS, and x86-64 and aarch64 Linux. Nothing was run on those targets. Zig prints notices about aarch64 feature names from its own LLVM; they are not diagnostics from this code.
- The hello program compiles and links for the same four targets.

On Linux x86-64 with GCC 16.2.1, the core tests, frame budget checks and native reload tests passed under `debug`, `release`, `asan-ubsan` and `tsan`.

The `webgpu` and `webgpu-js` suites passed on Linux x86-64 with a GeForce GTX 1660 Ti. Presentation, resize and Escape were exercised on Wayland and X11. A windowed run also exercised native and script replacement and script rollback.

GitHub Actions CI run `52903105017` passed 12/13 jobs:

- `native-matrix`: `ubuntu-latest` (x64), `ubuntu-24.04-arm` (arm64), `windows-latest` (x64 MSVC), `windows-11-arm` (arm64 MSVC), and `macos-15-intel` (x64). (`native-matrix` on `macos-latest` arm64 timed out waiting for a hosted runner; `quickjs (macos-latest)` arm64 passed in 36 s.)
- `quickjs` (Linux & macOS arm64), `quickjs-sanitize`, `sanitizers` (ASan + UBSan), `tsan`, `clang-tidy`, and `native-perf`.

Not verified:

- The scripts on Windows (`scripts/deoxidene.ps1`), since no PowerShell is installed here.
- WebGPU (SDL3 + `wgpu-native` + Dear ImGui) on Windows, macOS, and Linux arm64.
- `native-matrix (macos-latest, arm64-macos-release)` pending hosted runner capacity.

An earlier build directory kept a vcpkg toolchain in its CMake cache, although the presets no longer name one. The directories were removed and configured from scratch; the debug configure now shows no toolchain.

## Open risks

- **Zig is pre-1.0.** Each release changes the standard library. Keep the zig pin in one place once it is used.
- **Worker count on non-Linux.** On Linux, `JobSystem::available_cpus()` respects `sched_getaffinity`. On other platforms it still falls back to `std::thread::hardware_concurrency()`, though callers can always pass an explicit worker count.
- **Native reload scope.** The watcher handles a single source file. Header-only edits require a restart. Builds share the configured build tree, so use one host per build directory.
- **Mojo on Windows.** The core does not depend on Mojo, so this is a missed option rather than a blocker. Revisit when native Windows ships.
- **Noisy measurements.** The host had a load average of 6 to 10 during the call-overhead runs. Repeat the numbers on an idle machine before quoting them externally.
- **MSVC behaviour** of the `SmallVec`, `NotNull`, `Arena`, `Pool`, `JobSystem`, and native `Reload` code passed in CI run `52903105017` (`windows-latest` x64 and `windows-11-arm` arm64).
