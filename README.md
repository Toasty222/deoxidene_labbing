# deoxidene

A C++23 boilerplate that closes the ergonomic and distributability gap between C/C++ and Rust, without leaving the C++ ecosystem.

The architecture decisions, the execution tiers (native hot-reload plugins, QuickJS-NG scripts, WebGPU), the options we rejected, and the measurements behind them are in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md). For a step-by-step live-editing walkthrough using Deoxidene Studio and Vim, see [TUTORIAL.md](TUTORIAL.md).

## Gap closed

| Rust mechanism | deoxidene mechanism |
| --- | --- |
| `Result<T, E>` | `deoxidene::Result<T, E>` over `std::expected` (fallback: vendored `tl::expected`) |
| `Option<T>` | `std::optional<T>` used directly at API boundaries |
| Ownership/borrow checker | `NotNull<T*>`, `std::span`, `Owner<T>`, `Box<T>`/`Rc<T>` aliases over `unique_ptr`/`shared_ptr`, enforced by `.clang-tidy`'s `cppcoreguidelines-*`/`bugprone-*` gate |
| `cargo` | `CMakePresets.json`: one set of commands on every OS, no package manager |
| `cargo new` / `build` / `run` | `deoxidene.sh new` / `build` / `run`, or the same steps through `cmake --preset` |
| `cargo test` | `ctest --test-dir build/debug`, or `deoxidene.sh test` |
| Miri-class UB detection | `deoxidene.sh test-sanitize` (ASan + UBSan preset), gated in CI |
| `rustup target add` + cross-compile | CMake presets for x64 and arm64 on Linux, Windows and macOS |
| `cargo build --release` publishing | `.github/workflows/release.yml`: a tag push builds every target and uploads Release assets |

## Requirements

The default build uses three tools on every OS.

- CMake 3.25 or newer
- Ninja
- A C++23 compiler

Install Ninja with `winget install Ninja-build.Ninja` on Windows, `brew install ninja` on macOS, or `apt install ninja-build` on Linux.

The default build needs no package manager or network access. The optional JavaScript host also needs a C11 compiler. On first configure, its preset downloads [QuickJS-NG v0.19.0](https://github.com/quickjs-ng/quickjs/releases/tag/v0.19.0) and verifies the pinned SHA-256 digest.

The optional graphics presets require SDL3 development files (3.2 or newer with a CMake package), a compatible graphics driver and a display for windowed runs. On first configure, CMake downloads the platform archive for [wgpu-native v29.0.1.1](https://github.com/gfx-rs/wgpu-native/releases/tag/v29.0.1.1) and [Dear ImGui v1.93.1](https://github.com/ocornut/imgui/releases/tag/v1.93.1) and checks their SHA-256 digests. For offline use, set `FETCHCONTENT_SOURCE_DIR_WGPU_NATIVE` and `FETCHCONTENT_SOURCE_DIR_IMGUI` to the extracted directories.

The graphics presets were tested on Linux x86-64 with GCC 16.2.1. Core library and QuickJS-NG CI legs are verified across Linux, Windows (MSVC), and macOS; WebGPU verification on Windows and macOS is pending.

## Quickstart

The same commands work on Linux, macOS and Windows:

```
cmake --preset release
cmake --build build/release
build/release/examples/hello/deoxidene_hello 42
```

On Windows the binary is `build\release\examples\hello\deoxidene_hello.exe`.

Run the tests:

```
cmake --preset debug
cmake --build build/debug
ctest --test-dir build/debug --output-on-failure
```

The optional wrappers are `scripts/deoxidene.sh` on Linux and macOS and `scripts/deoxidene.ps1` on Windows. They run `new`, `build`, `run`, `host`, `host-js`, `host-gpu`, `host-gpu-js`, `studio`, `test`, `test-sanitize`, `tidy`, `bench` and `pgo` (plus `install-desktop` on Linux).

```powershell
.\scripts\deoxidene.ps1 run
.\scripts\deoxidene.ps1 new my-project
```

### Try native hot reload

1. Run `./scripts/deoxidene.sh host` from the repository root, or `.\scripts\deoxidene.ps1 host` in a Windows developer shell.
2. Open [plugins/counter.cpp](plugins/counter.cpp), change `kStep` from `1` to `5` and save. The terminal prints the new generation and step. The frame count and total continue from the previous plugin.
3. Try a syntax error and save again. The compiler reports it while the previous plugin keeps running. Fix the error and save to reload.
4. Press Ctrl+C to quit. For a short run, use `./scripts/deoxidene.sh host --frames 120`.

This console host watches a single source file and uses the configured build tree. Keep the compiler available and use one host per build directory. Restart after changing the shared API or build settings. Only use trusted code. Native plugins run inside the host process and a crashing plugin can take it down. Set `DEOXIDENE_BUILD_HOST=OFF` to omit the host and its tests.

### Share one counter between C++ and JavaScript

Run `./scripts/deoxidene.sh host-js` or `.\scripts\deoxidene.ps1 host-js`. The native plugin adds 1 per frame, then [scripts/js/counter.js](scripts/js/counter.js) adds `2n` to the same total. You should see `step=3`.

1. Change `2n` to `6n` and save. Look for `step=7`.
2. Change `kStep` in [plugins/counter.cpp](plugins/counter.cpp) to `4` and save. Look for `step=10`. Both edits preserve the running total.
3. Add `throw Error("undo")` after the JavaScript write. The host rolls back that write and keeps the previous script. Save a valid edit to recover. Press Ctrl+C to quit.

The script must define a synchronous `update(total, frame)` returning `undefined`. Only `total[0]` is writable host memory. Use BigInt literals such as `2n` because the view is a `BigInt64Array`. The frame number is a BigInt passed by value. See the [script contract](docs/ARCHITECTURE.md#counter-script-contract) for limits and failure handling.

To try a bounded run, use `./scripts/deoxidene.sh host-js --frames 3`. The unmodified demo finishes at `total=9`. A bounded run exits on script errors. For an offline build, point CMake's `FETCHCONTENT_SOURCE_DIR_QUICKJS_NG` cache variable at an extracted v0.19.0 source directory.

### Drive a WebGPU triangle with the counter

Run `./scripts/deoxidene.sh host-gpu` for native code alone or `./scripts/deoxidene.sh host-gpu-js` to include JavaScript. On Windows use `.\scripts\deoxidene.ps1` with the same arguments. Both commands pass `--window` to the host.

The triangle turns half a degree per counter unit. Try the live edits above to change its speed, or set the native step to `-1` in the native-only demo to reverse it. Resize the window to check the aspect ratio. Press Escape or close the window to quit.

Edit [the WGSL shader](shaders/triangle.wgsl) or [the compute shader](shaders/compute.wgsl) and save while the host runs to hot-reload them. Windowed runs include a **Deoxidene Controls** right-hand sidebar (**Tab** or **H** to hide/expand canvas) built with Dear ImGui, giving you live rotary dials (`Twist`, `Speed`, `Hue`, `Follow`), sliders (`Petals`, `Orbit R`, `Orbit Spd`, plus precision sliders — double-click any slider to type an exact value), `Look` buttons (`Classic`, `Prism`, `Tunnel`), `Reset Particles (R)`, `Defaults`, `Print Params`, and live FPS/generation readouts—all updating the 64-byte `Scene` uniform at 60 FPS with zero file writes. You can still edit `shaders/triangle.wgsl` and `shaders/compute.wgsl` directly and save to hot-reload. Waves and particles animate on a separate `scene.time` clock, so they keep moving even if you freeze the counter. Both shaders also read `scene.delta` (the combined C++ and JS counter step this frame, clamped to `[-64, 64]`) and `scene.pointer` (cursor position in centered, aspect-scaled units), so moving the pointer or changing live step speed immediately shapes the image. Syntax errors, incompatible bindings, missing entry points, empty or missing files, non-UTF-8 text and files over 1 MiB keep the previous pipeline running until you save a valid edit.

```sh
./scripts/deoxidene.sh host-gpu-js --frames 120 --timings
```

With the original files, expect `total=360` after 120 frames. The host reports `presented` and `skipped` separately because updates continue while minimized. `render_avg_us` measures CPU time spent submitting and presenting each frame, including waits. GPU execution time is unmeasured.

### One-click live studio (Vim)

```sh
./scripts/deoxidene.sh studio
```

This builds `webgpu-js` if needed, automatically loads `build/tools/usr/{bin,lib}` when present, starts the WebGPU window with output logged to `build/studio.log`, and opens [shaders/triangle.wgsl](shaders/triangle.wgsl), [shaders/compute.wgsl](shaders/compute.wgsl), [scripts/js/counter.js](scripts/js/counter.js) and [plugins/counter.cpp](plugins/counter.cpp) in a 2×2 Vim grid (override with `VISUAL` or `EDITOR`). The window title shows live `C++`, `JS`, `WGSL` and `CS` generation numbers. Quit your editor (`:qa` in Vim) to stop the host. Pass `--no-editor` to launch only the window with logs in the terminal.

On Linux, install a double-clickable desktop and application menu launcher with:

```sh
./scripts/deoxidene.sh install-desktop
```

### Measure frame work

Pass `--timings` to print a summary on exit. With the original counter, these runs end at totals of 120 and 360 respectively.

```sh
./scripts/deoxidene.sh host --frames 120 --timings
./scripts/deoxidene.sh host-js --frames 120 --js-budget-us 5000 --timings
```

The host targets 16,667 µs per frame. The script budget defaults to 10,000 µs and accepts 1–16,667 µs. Script loading, updates and fallback share the smaller of that budget and the time remaining in the frame. QuickJS checks the deadline cooperatively. A long native call or file read can still delay the frame.

- `work_avg_us` and `work_max_us` measure active work, excluding startup waits, console output and pacing sleep.
- `reload_avg_us` measures the native plugin handoff. `native_avg_us` measures the native update. `js_avg_us` and `js_max_us` include script polling and reload. `js_work_share` is a percentage of active work.
- `frame_overruns` counts frames over 16,667 µs. `js_overruns` counts script phases that reached their deadline. `js_skips` counts frames where native work left no time to start scripting.

See the [runtime lifecycle](docs/ARCHITECTURE.md#runtime-lifecycle) for startup, recovery and shutdown behavior.

### Run the tests

Run `./scripts/deoxidene.sh test` or `.\scripts\deoxidene.ps1 test` from the repository root. The default suite includes five checks.

- `deoxidene_tests` covers the core, including duplicate pool releases, stale handles and 10,000 generated pool operations.
- `frame_budget` checks 300 simulated frames after warm-up. Each frame reuses arena storage and a pooled buffer and runs parallel work.
- `frame_budget_probe` deliberately allocates once in the first measured frame. CTest expects the budget violation.
- `hot_reload` edits a separate plugin under the build directory. It covers startup, failed and successful replacements, state continuity, shutdown and restart. With QuickJS enabled it also checks native and script overruns.
- `host_smoke` runs the current sample plugin for three frames.

Run `./scripts/deoxidene.sh test quickjs` for two more tests. `script_counter` covers shared state, reload, rollback and execution limits. `invalid_script_budget` checks command-line validation. Use `test quickjs-sanitize` to instrument the interpreter and host with ASan and UBSan.

Run `./scripts/deoxidene.sh test webgpu` or `test webgpu-js` for three additional tests. All need a WebGPU adapter. `webgpu_pixels` reads back two offscreen frames to verify a half turn, `webgpu_reload` checks render WGSL replacement, `scene.time`, `scene.delta`, `scene.pointer`, invalid/incompatible edits, empty/missing files and recovery, and `webgpu_compute` reads back the ping-pong storage buffers to verify staging ring rotation, stateful persistence, reset, uniform reactivity, hot reload, rollback and recovery on temporary fixtures under the build directory. After building `webgpu`, run `./build/webgpu/tests/deoxidene_gpu_test --window` on a desktop to check presentation before and after a resize and the Escape key handler.

To see the frame checks directly after the debug build, run these commands from the repository root.

```sh
./build/debug/tests/deoxidene_frame_budget
./build/debug/tests/deoxidene_frame_budget --inject-allocation
```

The first command should report zero allocations. The second should report one allocation on frame 1 and exit with code 1. The counter observes global C++ allocation calls across threads in this test executable. Direct C allocations and custom allocators that bypass global `operator new` are outside its scope.

On GCC and Clang, `test-sanitize` runs the full suite and the hello example under ASan and UBSan.

## Target matrix

Native release presets: `x64-linux-release`, `arm64-linux-release`, `x64-windows-release`, `arm64-windows-release`, `x64-macos-release`, `arm64-macos-release`.

Development presets: `debug`, `release`, `native-perf`. Sanitizer presets: `asan`, `ubsan`, `asan-ubsan`, `tsan`. The sanitizer presets are for GCC and Clang only, not MSVC.

`cmake --list-presets` enumerates every preset in `CMakePresets.json`.

## Library selection

The rule: standard C++23 first, one vendored header only where a toolchain lacks a feature, and nothing that needs a package manager.

| Need | Choice | Why |
| --- | --- | --- |
| `Result` | `std::expected`, with the vendored `third_party/tl/expected.hpp` (tl::expected, CC0) as fallback | `<expected>` ships in libc++ from Xcode 15, in libstdc++ 12 and later, and in MSVC; the fallback keeps older Apple toolchains building without an Xcode upgrade |
| Non-owning view | `std::span` | Standard since C++20 |
| Owning pointers | `std::unique_ptr` and `std::shared_ptr`, as `Box` and `Rc` | Standard |
| Non-null pointer | `deoxidene::NotNull<T*>`, in `ownership.hpp` | Replaces GSL's `not_null`; terminates on a null value |
| Small vector | `deoxidene::SmallVec<T, N>`, in `containers.hpp` | Inline storage up to N elements, then `std::vector`; replaces Boost.Container's `small_vector` |
| Parsing | `std::from_chars` | Standard and locale-free |

## Memory and parallelism

| Need | Choice | Why |
| --- | --- | --- |
| Per-frame scratch memory | `deoxidene::Arena`, in `arena.hpp` | One block reserved up front; `reset()` reuses it; reports exhaustion instead of growing |
| Persistent objects that cycle | `deoxidene::Pool<T>`, in `pool.hpp` | Preallocated slots retain their buffers. Generation checks reject stale handles and duplicate releases. |
| Data-parallel loops | `deoxidene::JobSystem::parallel_for`, in `jobs.hpp` | Fixed worker threads; the caller takes part; a batch allocates nothing |

`Pool<T>::acquire()` now returns `std::optional<Pool<T>::Handle>`. Keep the entire handle and use it only with the pool that issued it. Use `pool.get(handle)` for a nullable borrowed pointer or `pool[handle]` when the handle is known to be live. Check the result of `pool.release(handle)` and discard any borrowed pointers and references on release.

The architecture behind these, and what is still planned, is in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

Rejected, and why:

| Library | Why not |
| --- | --- |
| Microsoft GSL | Only three aliases were used. It needs vcpkg or a fetch step on Windows. `std::span` and a 20-line `NotNull` cover the same ground. |
| Boost.Container | Installing Boost is heavy on Windows and the project used one container. `SmallVec` is about 50 lines. |
| mimalloc | It replaces the allocator on Linux and macOS when linked as a shared library. On Windows a static library does not reliably replace `new` and `delete`, and the override needs a DLL and a header in every translation unit. It cannot be a default on all three OSes. |
| vcpkg | Every machine must clone and bootstrap it and set `VCPKG_ROOT`. Dependencies built from source take minutes on each CI runner. |

## Native performance profile

The `native-perf` preset builds a Release for the build host with link-time optimization and `-march=native` tuning, plus the benchmark target. `./scripts/deoxidene.sh bench` (or `.\scripts\deoxidene.ps1 bench`) builds it and runs `deoxidene_bench`. The bench times `deoxidene::Result` parsing against a plain bool-returning parser, and `SmallVec` against `std::vector` with `reserve`. It exits non-zero if the two sides of either pair disagree.

- `DEOXIDENE_NATIVE_TUNE=ON` compiles for the build host's CPU. Those binaries do not run on other CPUs.
- `DEOXIDENE_LTO=ON` enables link-time optimization for deoxidene executables when the toolchain supports it.
- `DEOXIDENE_BUILD_BENCH=ON` builds the benchmarks in `bench/`.
- `DEOXIDENE_BUILD_TESTS=ON` builds the tests in `tests/`. The base preset turns it on.

Current numbers, measured with `deoxidene.sh bench` on one x86-64 Linux host (g++ 15.2, `native-perf`), best of 3 runs of 7 repeats each, in ns per operation:

| Benchmark | ns/op |
| --- | --- |
| parse, raw bool parser | 6.23 |
| parse, `Result` (`from_chars`) | 5.32 |
| collect 4 ints, `std::vector` with `reserve(4)` | 9.18 |
| collect 4 ints, `SmallVec<int, 8>` | 1.47 |

- Numbers move between runs and sessions on the same host. Two earlier sessions measured the raw parser at 5.6 to 5.8 ns. Compare runs from one session only.
- `SmallVec` avoids the heap only while the collection fits in N. Use `std::vector` for collections that can grow past it.
- The collection benchmarks force each container into memory before reading it. Without that, the optimizer removes the storage and the numbers measure nothing.

The older flag comparison below was measured before the current parser and `SmallVec`. Its numbers are not comparable to the table above.

| Build | raw | `Result` |
| --- | --- | --- |
| Release, `-O2 -g` (`RelWithDebInfo`) | 6.18 | 6.74 |
| `-O3` | 6.19 | 6.96 |
| `-O3 -march=native` | 6.18 | 6.30 |
| `-O3` with LTO | 6.34 | 6.81 |
| `native-perf` (`-O3`, LTO, `-march=native`) | 5.71 | 6.03 |
| `native-perf` with PGO (`deoxidene.sh pgo`) | 4.71 | 4.81 |

PGO here is trained on the same benchmark it is measured on, so the last row is in-sample. For a real application, profile your own representative workload. `deoxidene.sh pgo` is GCC only.

## Install the agent skill

Copy `skill/deoxidene/SKILL.md` into `~/.claude/skills/deoxidene/` (or your agent's skill directory) to teach an AI agent the invariants: always `Result<T,E>` not exceptions, always `NotNull` and `Owner` instead of raw owning pointers, always run `tidy` and `test-sanitize` before declaring a change done, and always drive builds through the presets.

## License

Dual-licensed under MIT (`LICENSE-MIT`) or Apache-2.0 (`LICENSE-APACHE`), your choice, matching Rust's own convention. The vendored `third_party/tl` header is CC0.
