# deoxidene

Build and modify C++23 code in a deoxidene-based project using the repository's ownership conventions, static checks, tests and build wrappers.

## Semantic anchors for runtime work

- **[Walking Skeleton](https://llm-coding.github.io/Semantic-Anchors/anchor/walking-skeleton/).** Keep one executable path through the tiers. With the shipped inputs, `host-js --frames 3` exercises the native plugin, JavaScript and host-owned state and ends at `total=9`.
- **[Design by Contract](https://llm-coding.github.io/Semantic-Anchors/anchor/design-by-contract/).** State who owns each buffer, when a borrow expires and what happens on failure. For the counter, retain the host's stable storage through runtime teardown. Test that a rejected script restores the post-native total. Run the previous callback once if time remains and defer it to the next frame on timeout.
- **[Thin Vertical Slice](https://llm-coding.github.io/Semantic-Anchors/anchor/thin-vertical-slice/).** Deliver a user-observable change with its host integration, editable example, failure case and CTest coverage. Try the example in a temporary scaffold when editing files automatically.
- **[YAGNI](https://llm-coding.github.io/Semantic-Anchors/anchor/yagni/).** Expose only the data a demonstrated feature needs. The counter needs a one-element typed array and a frame number. Defer general binding generators and additional runtimes until a concrete use case requires them.

## Invariants (non-negotiable, every emission)

- **Errors are `deoxidene::Result<T, E>`, never exceptions.** Include `deoxidene/result.hpp`. Return `deoxidene::Fail<E, T>(err)` / `deoxidene::Ok<T, E>(val)`. Never `throw`. Compile with `-fno-exceptions` to make violations a compile error. `Result` is `std::expected`; the vendored `third_party/tl/expected.hpp` is used only when `<expected>` is unavailable.
- **Keep the core offline and C++23-first.** Use the vendored expected fallback where needed. Keep QuickJS-NG private to the opt-in host and its tests. Use these in-house headers:
  - `deoxidene/ownership.hpp`: `NotNull<T*>` (non-null contract at API boundaries), `Span<T>` (= `std::span<T>`), `Owner<T>` (= `T`, documentation only), `Box<T>` (unique ownership), `Rc<T>` (shared ownership).
  - `deoxidene/containers.hpp`: `SmallVec<T, N>` (no heap allocation up to N elements). Element types must be trivially copyable and default-constructible. Use `std::vector` once a collection can outgrow N.
  - `deoxidene/arena.hpp`: `Arena` (one reserved block, bump allocation, `reset()` reuses it). `allocate<T>(n)` returns `Result<std::span<T>, ArenaError>`; `T` must be trivially destructible. Frame-scoped data lives here. A span is invalid after `reset()`.
  - `deoxidene/pool.hpp`: `Pool<T>(capacity)` preallocates persistent slots. Keep the complete `Pool<T>::Handle` from `acquire()` with its originating pool. Use `get(handle)` when a handle might be stale. Check the `Result<void, PoolError>` from `release(handle)`. Release invalidates all borrows and preserves the slot's contents for reuse.
  - `deoxidene/jobs.hpp`: `JobSystem` (fixed workers, `default_workers()` is one less than the hardware threads). `parallel_for(count, chunk, body)` calls `body(begin, end)` on disjoint ranges. The body must be const-callable and must not throw. Calls are serialized, so a body must not call `parallel_for` itself, and only one thread submits at a time.
- **No raw owning pointers, ever.** Include `deoxidene/ownership.hpp`. Use `Box<T>`, `Rc<T>`, `Span<T>`, `NotNull<T*>`. Never `new`/`delete`, never a bare `T*` parameter that could be null without a documented reason.
- **Every change is verified via this repo's own scripts, never raw `cmake`/`clang++` invocations directly** (except transient standalone syntax checks during authoring, which must still be followed by the real preset build before declaring done). Use `scripts/deoxidene.ps1` on Windows (no WSL/git-bash dependency required), `scripts/deoxidene.sh` on Linux/macOS:
  - `build [preset]` — configure + build a preset (default `release`).
  - `test [preset]` — build a preset (default `debug`), then run its CTest suite from `tests/` with output on failure. Must exit 0 before a change is done.
  - `tidy` — clang-tidy gate for the core headers. Must return zero project warnings before a change is done.
  - `host-js --frames 120 --timings --js-budget-us 5000` — measure the optional native and JavaScript counter. Verify runtime changes with `test quickjs` and `test quickjs-sanitize` in addition to the native checks.
  - `test webgpu` and `test webgpu-js` — verify the rendered pixels on a machine with SDL3 development files and a WebGPU adapter. On a desktop, `host-gpu-js --frames 120 --timings` extends the Walking Skeleton through presentation. Check for `total=360` with the shipped inputs and inspect the presented and skipped counts.
  - `test-sanitize` — ASan + UBSan build and run. Must exit 0 on the real path before a change is done.
  - `run [preset] [args]` — build then run the example.
  - `bench` — build the `native-perf` preset (LTO, host CPU tuning, benchmarks) and run `deoxidene_bench`. Exits non-zero if the Result and raw parsers disagree.
  - `pgo` — profile-guided build of `native-perf`: instrumented build, trains on `deoxidene_bench`, then rebuilds optimized from that profile. GCC only.
- **Cross-target claims require the real preset, not an assumption.** `cmake --list-presets` names every supported triplet (native x64/arm64 across Linux/Windows/macOS). A change claimed "portable" without exercising the relevant preset (locally if the toolchain is present, otherwise via this repo's CI matrix in `.github/workflows/ci.yml`) is an unwitnessed claim.
- **`.clang-tidy` at repo root is the sole style/safety authority.** Never add a per-file suppression without a `// NOLINT(check-name): reason` comment naming why.

## Workflow

1. Read the existing header/example shapes in `include/deoxidene/` and `examples/hello/main.cpp` before adding new code — match the established Result/ownership idiom rather than inventing a parallel one.
2. Write the change using `Result<T,E>` and the `deoxidene::` ownership aliases exclusively.
3. Run `./scripts/deoxidene.sh test` — the CTest suite must pass.
4. Run `./scripts/deoxidene.sh tidy` — fix every warning before proceeding.
5. Run `./scripts/deoxidene.sh test-sanitize` — a clean run is required; any ASan/UBSan abort means the change has a real memory-safety or UB defect to fix, not suppress.
6. If the change touches a specific target triplet's concerns (MSVC-specific sanitizer absence, etc.), verify against that preset directly, or push and watch the corresponding CI matrix leg.
7. Never leave a `TODO`/`FIXME`/deferred-verification marker in place of running steps 3–6.

## Common commands (verified against this repo)

```bash
cmake --list-presets                     # enumerate every declared build target
./scripts/deoxidene.sh build release     # native release build
./scripts/deoxidene.sh test              # debug build + CTest suite — must exit 0
./scripts/deoxidene.sh test-sanitize     # ASan+UBSan build and run — must exit 0
./scripts/deoxidene.sh test tsan         # ThreadSanitizer build and run, for JobSystem changes
./scripts/deoxidene.sh tidy              # clang-tidy gate — must be warning-free
./scripts/deoxidene.sh run release 7     # build then run the hello example with arg 7
./scripts/deoxidene.sh bench             # native-perf build + run benchmark
```
