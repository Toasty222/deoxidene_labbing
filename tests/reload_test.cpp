#include <chrono>
#include <cstdio>
#include <fstream>
#include <thread>

#include "runtime.hpp"

namespace {

using namespace std::chrono_literals;
using deoxidene::host::Change;
using deoxidene::host::LifecycleError;
using deoxidene::host::Phase;

auto edit(const char* source) -> bool {
    std::ofstream file{DEOX_SOURCE};
    file << "#include \"plugin_api.hpp\"\n" << source << '\n';
    file.close();
    return file.good();
}

constexpr auto initial = R"(
void update(DeoxState* state) noexcept { state->total += 1; }
DEOX_EXPORT const DeoxPluginApi* deox_plugin_api() noexcept {
    static constexpr DeoxPluginApi api{kDeoxAbi, update};
    return &api;
})";

constexpr auto incompatible = R"(
void update(DeoxState* state) noexcept { state->total = -1; }
DEOX_EXPORT const DeoxPluginApi* deox_plugin_api() noexcept {
    static constexpr DeoxPluginApi api{kDeoxAbi + 1, update};
    return &api;
})";

constexpr auto replacement = R"(
void update(DeoxState* state) noexcept { state->total += 7; }
DEOX_EXPORT const DeoxPluginApi* deox_plugin_api() noexcept {
    static constexpr DeoxPluginApi api{kDeoxAbi, update};
    return &api;
})";

}  // namespace

auto main() -> int {
    if (!edit(initial)) {
        return 1;
    }
    deoxidene::host::Runtime runtime;
    deoxidene::host::RuntimeConfig config{
        .plugin = {.source = DEOX_SOURCE, .target = DEOX_TARGET, .module = DEOX_MODULE}};
    const auto& state = runtime.state();
    const auto& times = runtime.timings();
    const auto stopped = runtime.update();
    if (stopped || stopped.error() != LifecycleError::stopped || !runtime.initialize(config) ||
        runtime.phase() != Phase::waiting || runtime.initialize(config)) {
        std::fputs("Invalid startup transition\n", stderr);
        return 1;
    }
    int step = 0;
    const auto await = [&](Change expected, int next_step) {
        const auto deadline = std::chrono::steady_clock::now() + 15s;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto previous = state;
            const auto frame = runtime.update();
            if (!frame || frame->script_error || times.samples != state.frames) {
                return false;
            }
            const auto event = frame->change;
            if (event != Change::none && event != expected) {
                std::fprintf(stderr, "Received event %d, expected %d\n",
                             static_cast<int>(event), static_cast<int>(expected));
                return false;
            }
            if (event == Change::activated) {
                step = next_step;
            }
            if (state.frames != previous.frames + (step != 0) || state.total != previous.total + step) {
                std::fputs("Lost state or used the wrong plugin at a frame boundary\n", stderr);
                return false;
            }
            if (event == expected) {
                return true;
            }
            std::this_thread::sleep_for(2ms);
        }
        std::fprintf(stderr, "Timed out awaiting event %d\n", static_cast<int>(expected));
        return false;
    };

    if (!await(Change::activated, 1) ||
        !edit("#error intentional compile failure") || !await(Change::build_failed, 1) ||
        !edit("DEOX_EXPORT int other_symbol() { return 1; }") || !await(Change::missing_entry, 1) ||
        !edit(incompatible) || !await(Change::invalid_api, 1) ||
        !edit(replacement) || !await(Change::activated, 7) ||
        !edit(initial) || !await(Change::activated, 1)) {
        return 1;
    }
    if (runtime.phase() != Phase::running || runtime.generation() != 3 || times.script.count() != 0) {
        return 1;
    }
    const auto frames = state.frames;
    runtime.shutdown();
    runtime.shutdown();
    if (runtime.phase() != Phase::stopped || runtime.update() || times.samples != frames ||
        !runtime.initialize(config) || state.frames || state.total || times.samples || runtime.generation()) {
        std::fputs("Shutdown or restart failed\n", stderr);
        return 1;
    }
    step = 0;
    if (!await(Change::activated, 1) || times.samples != 1 || state.total != 1) {
        return 1;
    }
    runtime.shutdown();
#ifdef DEOX_HAS_QUICKJS
    config.script = "overrun-fixture.js";
    config.script_budget = 0us;
    if (runtime.initialize(config)) {
        return 1;
    }
    config.script_budget = 5ms;
    {
        std::ofstream script{config.script};
        script << "function update(t) { t[0] = 99n; while (true) {} }";
        if (!script) {
            return 1;
        }
    }
    if (!runtime.initialize(config)) {
        return 1;
    }
    const auto deadline = std::chrono::steady_clock::now() + 15s;
    while (state.frames == 0 && std::chrono::steady_clock::now() < deadline) {
        const auto frame = runtime.update();
        if (!frame || (state.frames && !frame->script_error)) {
            return 1;
        }
        std::this_thread::sleep_for(2ms);
    }
    if (times.samples != 1 || state.total != 1 || times.script_overruns != 1 ||
        times.peak_script != times.script || times.peak_frame != times.reload + times.native + times.script ||
        !runtime.update() || state.total != 2) {
        std::fputs("Budget enforcement, timing or native recovery failed\n", stderr);
        return 1;
    }
    runtime.shutdown();

    // Charge the missed frame to native work. The script must not start.
    if (!edit(R"(
        #include <thread>
        void update(DeoxState* state) noexcept {
            std::this_thread::sleep_for(std::chrono::milliseconds{25});
            ++state->total;
        }
        DEOX_EXPORT const DeoxPluginApi* deox_plugin_api() noexcept {
            static constexpr DeoxPluginApi api{kDeoxAbi, update};
            return &api;
        })") || !runtime.initialize(config)) {
        return 1;
    }
    const auto slow_deadline = std::chrono::steady_clock::now() + 15s;
    while (state.frames == 0 && std::chrono::steady_clock::now() < slow_deadline) {
        if (!runtime.update()) {
            return 1;
        }
        std::this_thread::sleep_for(2ms);
    }
    if (times.script_skips != 1 || times.frame_overruns != 1 || times.script_overruns ||
        times.script.count() || state.total != 1) {
        std::fputs("Native overrun incorrectly charged to JavaScript\n", stderr);
        return 1;
    }
    runtime.shutdown();
#endif
    std::puts("Lifecycle, reload, state continuity and timing checks passed");
    return 0;
}
