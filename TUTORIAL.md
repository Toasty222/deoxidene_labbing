# Deoxidene Tutorial

This hands-on guide walks through live editing all three Deoxidene tiers—**WGSL shaders**, **QuickJS-NG JavaScript**, and **native C++**—using **Deoxidene Studio** for fast testing and iteration.

> For project invariants, architecture choices, and benchmarks, see [README.md](README.md) and [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## 1. Prerequisites

On Linux (tested on x86-64 with GCC 16.2.1):

- CMake 3.25+, Ninja, C++23 compiler, C11 compiler (for QuickJS-NG)
- SDL3 development files (3.2+) and a WebGPU-capable driver with a display
- Vim (default editor for `studio`; override with `VISUAL` or `EDITOR`)

The first `webgpu-js` configure downloads pinned, SHA-256-verified archives for QuickJS-NG v0.19.0 and wgpu-native v29.0.1.1. The default core build remains completely offline.

## 2. Launch Deoxidene Studio

On Linux, install the double-clickable desktop and application menu launcher once:

```sh
./scripts/deoxidene.sh install-desktop
```

From then on, either double-click **Deoxidene Studio** on your desktop, or run:

```sh
./scripts/deoxidene.sh studio
```

On Windows PowerShell:

```powershell
.\scripts\deoxidene.ps1 studio
```

`studio` builds `webgpu-js` if needed, loads `build/tools/usr/{bin,lib}` automatically when present, launches the live WebGPU window, and opens all four editable files in a 2×2 Vim grid:

| Vim split | Tier | What it controls |
| --- | --- | --- |
| `shaders/triangle.wgsl` (top-left) | Tier 2 (Render WGSL) | Visual look, waves, colors, cursor warp, speed glow |
| `plugins/counter.cpp` (top-right) | Tier 0 (Native C++) | Compiled native plugin logic with zero GC |
| `shaders/compute.wgsl` (bottom-left) | Tier 2 (Compute WGSL) | 64-particle GPU simulation writing shared storage |
| `scripts/js/counter.js` (bottom-right) | Tier 1 (QuickJS-NG) | Instant gameplay/logic edits over shared host memory |

The host prints reload output, build errors, and validation messages to `build/studio.log` so Vim's screen stays clean.

**Useful studio tips:**

- **Watch generations in the window title:** `Deoxidene  |  C++ g1 · JS g1 · WGSL g1 · CS g1  |  Esc: quit`. Every successful hot reload bumps its tier's counter (`g2`, `g3`, ...).
- **Watch the live log while editing:** Run `tail -f build/studio.log` in another terminal (or check `:e build/studio.log` inside Vim).
- **Window only (logs in terminal):** `./scripts/deoxidene.sh studio --no-editor`.
- **Switch splits in Vim:** `Ctrl-w h` / `Ctrl-w l` (left/right), `:w` saves and triggers hot reload immediately, `:qa` exits Vim and cleanly stops the host window.

Move your cursor over the WebGPU window right away—the ribbons follow `scene.pointer`.

## 3. Edit Tier 2: WGSL Shader Hot Reload

In the **`shaders/triangle.wgsl`** split, edit formulas directly and run `:w` (no restart needed)—or use the **Deoxidene Controls** right-hand sidebar in the window (**`Tab`** or **`H`** to hide/expand canvas) to tweak `Look`, `Petals`, `Twist`, `Speed`, `Hue`, `Orbit R`, `Orbit Spd`, and `Follow` in real time with rotary dials and sliders (click **Print Params** to dump the current values to stdout).

Look for **`WGSL g2`** in the window title when saving a shader edit. Move the pointer across the tunnel to shift its vanishing point.

### Uniform contract

Every shader receives the fixed 64-byte `Scene` uniform at `@group(0) @binding(0)`:

| Field | WGSL type | Meaning |
| --- | --- | --- |
| `size` | `vec2f` | Target dimensions in pixels |
| `angle` | `f32` | Rotation angle in radians (`720` counter units = 1 turn) |
| `srgb` | `f32` | `1.0` for sRGB targets, `0.0` otherwise |
| `time` | `f32` | Seconds since startup (independent of the counter) |
| `delta` | `f32` | Combined C++ + JS step this frame, clamped to `[-64, 64]` |
| `pointer` | `vec2f` | Cursor in centered, aspect-scaled units (`0, 0` when unused) |
| `look` | `f32` | `0` = classic, `1` = prism, `2` = tunnel |
| `petals` | `f32` | Radial petal / ridge count (`1..32`) |
| `twist` | `f32` | Spiral twist (`-8..8`) |
| `speed` | `f32` | Wave animation speed (`0..3`) |
| `hue` | `f32` | Palette offset in turns (`0..1`) |
| `orbit_radius` | `f32` | Compute particle orbit radius (`0.1..1.2`) |
| `orbit_speed` | `f32` | Compute particle orbit speed (`-3..3`) |
| `follow` | `f32` | Compute particle follow elasticity (`0.01..1.0`) |

### Test shader rollback

Break a line (for example, `const PETALS = oops;`) and save (`:w`). The window keeps running the previous valid generation without crashing or closing, and `build/studio.log` records the validation error. Fix the line and `:w` to recover—the generation bumps cleanly.

### Edit the compute shader (`shaders/compute.wgsl`)

In the bottom-left split, tweak `ORBIT_RADIUS`, `ORBIT_SPEED`, `SPREAD`, or `FOLLOW` and save (`:w`). The compute pass runs a stateful ping-pong simulation over 64 `vec4f` particles (reads previous frame from `@binding(1)`, writes next frame to `@binding(2)`), which `triangle.wgsl` reads in the same command submission with zero CPU copy. Press **`R`** in the window to reset particles back to a clean ring. Look for **`CS g2`** in the window title. Invalid compute edits roll back the exact same way.

## 4. Edit Tier 1: QuickJS-NG Hot Reload

Switch to the **`scripts/js/counter.js`** split. JavaScript runs right after the native plugin and borrows `DeoxState::total` through a one-element `BigInt64Array` (zero-copy; always use BigInt literals like `2n`).

Try replacing the body of `update(total, frame)` and saving (`:w`):

| Edit inside `update(total, frame)` | Effect (with C++ `kStep = 1`) |
| --- | --- |
| `total[0] += 10n;` | Faster spin and brighter `scene.delta` glow |
| `total[0] -= 1n;` | Freeze rotation (`scene.time` waves keep moving) |
| `total[0] -= 6n;` | Reverse rotation |
| `total[0] += BigInt(Math.round(Math.sin(Number(frame) * 0.08) * 6));` | Layer a live wobble onto the native spin |

Look for **`JS g2`** in the window title.

### Test JavaScript rollback

```js
function update(total, frame) {
    total[0] = 0n;
    throw Error("Testing rollback");
}
```

Save with `:w`. The host rolls back the write to `total[0]`, keeps the previous script active (if valid), and logs the error to `build/studio.log`. Save a valid `update` to recover.

> **Important:** `update(total, frame)` must be synchronous, return `undefined`, leave no queued jobs, and keep `total[0]` within `±(2⁶² - 1)`. Each script phase is bounded by the smaller of `--js-budget-us` (default `10000` µs) and the remaining frame time.

## 5. Edit Tier 0: Native C++ Hot Reload

Switch to the **`plugins/counter.cpp`** split. Change `kStep` and save (`:w`):

```cpp
constexpr int kStep = 5;
```

The host compiles the plugin shared library on a background thread without blocking frames, checks the ABI (`kDeoxAbi`), and swaps it in at the next frame boundary while preserving `DeoxState::total` and `DeoxState::frames`. Look for **`C++ g2`** in the window title.

### Test native compile failure recovery

Introduce a syntax error (e.g., remove a semicolon) and save. Compiler diagnostics go to `build/studio.log`, while the previous plugin keeps running uninterrupted. Fix the typo and save to reload.

## 6. Fast Test Loop with Studio

When iterating on a feature or shader:

1. Keep **Deoxidene Studio** open while tweaking `triangle.wgsl`, `counter.js`, and `counter.cpp`.
2. Restore the shipped defaults before committing or running baseline checks:
   - `plugins/counter.cpp`: `constexpr int kStep = 1;`
   - `scripts/js/counter.js`: `total[0] += 2n;`
   - `shaders/triangle.wgsl`: `LOOK = 1`, `PETALS = 9.0`, `TWIST = 2.4`, `SPEED = 0.65`, `HUE = 0.0`
3. Quit Vim (`:qa`) so the host exits cleanly and flushes final timing stats to `build/studio.log`.
4. Verify the Walking Skeleton contract and test suites:

```sh
./scripts/deoxidene.sh host-gpu-js --frames 3
# Expect: total=9 step=3

./scripts/deoxidene.sh host-gpu-js --frames 120 --timings
# Expect: total=360 step=3, presented=120, skipped=0

./scripts/deoxidene.sh test webgpu-js
./scripts/deoxidene.sh tidy
./scripts/deoxidene.sh test-sanitize
```

## 7. Build Your Own Project

Scaffold a standalone copy from this template:

```sh
./scripts/deoxidene.sh new my-app
cd my-app
./scripts/deoxidene.sh test
```

Core conventions to follow when writing new C++ code:

- Return `deoxidene::Result<T, E>` (no exceptions) and never use raw owning pointers (`Box`, `Rc`, `Span`, `NotNull`).
- Put frame-scoped scratch data in `Arena` and persistent cycling objects in generation-checked `Pool<T>`.
- Parallelize disjoint loops with `JobSystem::parallel_for`.
- Drive builds, tests, sanitizers, and `clang-tidy` through `scripts/deoxidene.sh` (or `scripts/deoxidene.ps1`).
