#include <atomic>
#include <chrono>
#include <csignal>
#include <iomanip>
#include <iostream>
#include <optional>
#include <span>
#include <string_view>
#include <thread>
#include <utility>

#include "deoxidene/parse.hpp"
#include "runtime.hpp"

namespace {

using deoxidene::host::Change;
constexpr std::uint64_t kReportInterval = 60;

auto stop_flag() noexcept -> std::atomic_flag& {
    static constinit std::atomic_flag stopped{};
    return stopped;
}

auto reason(Change change) -> const char* {
    switch (change) {
        case Change::source_missing:
            return "Source unavailable";
        case Change::build_failed:
            return "Build failed";
        case Change::load_failed:
            return "Module load failed";
        case Change::missing_entry:
            return "Missing deox_plugin_api";
        case Change::invalid_api:
            return "Incompatible ABI or invalid callback";
        default:
            return "Unknown error";
    }
}

struct Options {
    std::uint64_t frames{};
    bool timings{};
#ifdef DEOX_HAS_WEBGPU
    bool window{};
#endif
    std::chrono::microseconds budget = deoxidene::host::kScriptBudget;
};

auto parse_options(std::span<char*> args) -> std::optional<Options> {
    Options options{};
    while (!args.empty()) {
        const std::string_view flag{args.front()};
        args = args.subspan(1);
#ifdef DEOX_HAS_WEBGPU
        if (flag == "--window") {
            options.window = true;
            continue;
        }
#endif
        if (flag == "--timings") {
            options.timings = true;
            continue;
        }
        if (args.empty()) {
            return std::nullopt;
        }
        const auto value = deoxidene::parse_positive_int(args.front());
        args = args.subspan(1);
        if (!value || *value <= 0) {
            return std::nullopt;
        }
        if (flag == "--frames") {
            options.frames = static_cast<std::uint64_t>(*value);
#ifdef DEOX_SCRIPT
        } else if (flag == "--js-budget-us" && *value <= deoxidene::host::kFramePeriod.count()) {
            options.budget = std::chrono::microseconds{*value};
#endif
        } else {
            return std::nullopt;
        }
    }
    return options;
}

void print_timings(const deoxidene::host::Timings& stats) {
    const auto us = [](auto duration) { return std::chrono::duration<double, std::micro>{duration}.count(); };
    const double samples = stats.samples ? static_cast<double>(stats.samples) : 1.0;
    const auto work = stats.reload + stats.native + stats.script + stats.render;
    const double share = us(work) > 0 ? 100.0 * us(stats.script) / us(work) : 0;
    std::cout << std::fixed << std::setprecision(2)
              << "frames=" << stats.samples << " work_avg_us=" << us(work) / samples
              << " work_max_us=" << us(stats.peak_frame) << " frame_overruns=" << stats.frame_overruns
              << "\nreload_avg_us=" << us(stats.reload) / samples << " native_avg_us=" << us(stats.native) / samples
              << " js_avg_us=" << us(stats.script) / samples << " js_max_us=" << us(stats.peak_script)
              << " js_work_share=" << share << "% js_overruns=" << stats.script_overruns
              << " js_skips=" << stats.script_skips << '\n';
    if (stats.presented || stats.skipped) {
        std::cout << "render_avg_us=" << us(stats.render) / samples << " presented=" << stats.presented
                  << " skipped=" << stats.skipped << '\n';
    }
}

auto run(deoxidene::host::Runtime& runtime, std::uint64_t limit) -> int {
    const auto& state = runtime.state();
    while (!stop_flag().test()) {
        const auto start = std::chrono::steady_clock::now();
        const auto previous = state.total;
        const auto frame = runtime.update();
        if (!frame) {
            std::cerr << (frame.error() == deoxidene::host::LifecycleError::graphics ?
                          "WebGPU presentation failed\n" : "Cannot update a stopped runtime\n");
            return 1;
        }
        if (frame->close_requested) {
            break;
        }
        if (frame->change != Change::none && frame->change != Change::activated) {
            std::cerr << reason(frame->change)
                      << (runtime.generation() ? ". Keeping the active plugin.\n" : ". Waiting for a valid edit.\n");
            if (limit && !runtime.generation()) {
                return 1;
            }
        }
        if (frame->script_error) {
            std::cerr << "counter.js: " << *frame->script_error << '\n';
            if (limit) {
                return 1;
            }
        }
        if (frame->script_changed) {
            std::cout << "Activated counter.js generation " << runtime.script_generation() << '\n';
        }
        const bool changed = frame->change == Change::activated || frame->script_changed;
        if (runtime.generation() && (changed || state.frames % kReportInterval == 0 || state.frames == limit)) {
            std::cout << "generation=" << runtime.generation() << " frame=" << state.frames
                      << " total=" << state.total << " step=" << state.total - previous << '\n' << std::flush;
        }
        if (limit && state.frames >= limit) {
            break;
        }
        std::this_thread::sleep_until(start + deoxidene::host::kFramePeriod);
    }
    return 0;
}

}  // namespace

auto main(int argc, char** argv) -> int {
    const auto options = parse_options(std::span{argv, static_cast<std::size_t>(argc)}.subspan(1));
    if (!options) {
        std::cerr << "Usage: deoxidene_host [--frames N] [--timings]"
#ifdef DEOX_HAS_WEBGPU
                     " [--window]"
#endif
#ifdef DEOX_SCRIPT
                   " [--js-budget-us 1..16667]"
#endif
                     "\n";
        return 2;
    }
    std::signal(SIGINT, [](int) { stop_flag().test_and_set(); });
    deoxidene::host::RuntimeConfig config{
        .plugin = {.source = DEOX_SOURCE, .target = DEOX_TARGET, .module = DEOX_MODULE}};
#ifdef DEOX_HAS_WEBGPU
    config.window = options->window;
#endif
#ifdef DEOX_SCRIPT
    config.script = DEOX_SCRIPT;
    config.script_budget = options->budget;
    std::cout << "Watching " << DEOX_SCRIPT << " with a " << config.script_budget.count() << " us script budget\n";
#endif
    std::cout << "Watching " << DEOX_SOURCE << "\nEdit kStep and save. Press Ctrl+C to exit.\n" << std::flush;
    deoxidene::host::Runtime runtime;
    if (!runtime.initialize(std::move(config))) {
        std::cerr << "Runtime initialization failed\n";
        return 1;
    }
    const auto result = run(runtime, options->frames);
    runtime.shutdown();
    if (options->timings) {
        print_timings(runtime.timings());
    }
    return result;
}
