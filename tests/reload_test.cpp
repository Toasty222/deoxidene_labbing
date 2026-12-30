#include <chrono>
#include <cstdio>
#include <fstream>
#include <thread>

#include "reload.hpp"

namespace {

using namespace std::chrono_literals;
using deoxidene::host::Change;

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
    deoxidene::host::Reload reload{{DEOX_SOURCE, DEOX_TARGET, DEOX_MODULE}};
    DeoxState state{};
    int step = 0;
    const auto await = [&](Change expected, int next_step) {
        const auto deadline = std::chrono::steady_clock::now() + 15s;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto previous = state;
            const auto event = reload.tick(state);
            if (event != Change::none && event != expected) {
                std::fprintf(stderr, "Received event %d, expected %d\n", int(event), int(expected));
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
        std::fprintf(stderr, "Timed out awaiting event %d\n", int(expected));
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
    std::puts("Live edits preserved host state across failed and successful builds");
    return 0;
}
