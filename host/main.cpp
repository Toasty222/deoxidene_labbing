#include <atomic>
#include <chrono>
#include <cinttypes>
#include <csignal>
#include <cstdio>
#include <string_view>
#include <thread>

#include "deoxidene/parse.hpp"
#include "reload.hpp"
#ifdef DEOX_SCRIPT
#include "script.hpp"
#endif

namespace {

using deoxidene::host::Change;
std::atomic_flag stopped{};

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

}  // namespace

auto main(int argc, char** argv) -> int {
    std::uint64_t limit = 0;
    if (argc == 3 && std::string_view{argv[1]} == "--frames") {
        const auto count = deoxidene::parse_positive_int(argv[2]);
        if (count && *count > 0) {
            limit = static_cast<std::uint64_t>(*count);
        }
    }
    if (argc != 1 && !limit) {
        std::fputs("Usage: deoxidene_host [--frames N]\n", stderr);
        return 2;
    }
    std::signal(SIGINT, [](int) { stopped.test_and_set(); });
    std::printf("Watching %s\nEdit kStep and save. Press Ctrl+C to exit.\n", DEOX_SOURCE);
    std::fflush(stdout);
    deoxidene::host::Reload reload{{DEOX_SOURCE, DEOX_TARGET, DEOX_MODULE}};
    DeoxState state{};
#ifdef DEOX_SCRIPT
    deoxidene::host::CounterScript script{state, DEOX_SCRIPT};
    std::printf("Watching %s after each native update\n", DEOX_SCRIPT);
#endif
    unsigned generation = 0;
    while (!stopped.test()) {
        const auto start = std::chrono::steady_clock::now();
        const auto previous = state.total;
        const auto change = reload.tick(state);
        if (change == Change::activated) {
            ++generation;
        } else if (change != Change::none) {
            std::fprintf(stderr, "%s. %s\n", reason(change),
                         generation ? "Keeping the active plugin." : "Waiting for a valid edit.");
            if (limit && !generation) {
                return 1;
            }
        }
        bool changed = change == Change::activated;
#ifdef DEOX_SCRIPT
        if (generation) {
            const auto prior = script.generation();
            const auto result = script.tick(start);
            if (!result) {
                std::fprintf(stderr, "counter.js: %s\n", result.error().c_str());
                if (limit) {
                    return 1;
                }
            }
            if (script.generation() != prior) {
                std::printf("Activated counter.js generation %u\n", script.generation());
                changed = true;
            }
        }
#endif
        if (generation && (changed || state.frames % 60 == 0 || state.frames == limit)) {
            std::printf("generation=%u frame=%" PRIu64 " total=%" PRId64 " step=%" PRId64 "\n",
                        generation, state.frames, state.total, state.total - previous);
            std::fflush(stdout);
        }
        if (limit && state.frames >= limit) {
            break;
        }
        std::this_thread::sleep_until(start + std::chrono::microseconds{16'667});
    }
    return 0;
}
