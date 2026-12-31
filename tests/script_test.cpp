#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>

#include "script.hpp"

auto main() -> int {
    using namespace std::chrono_literals;
    using deoxidene::host::CounterScript;
    namespace fs = std::filesystem;

    const fs::path path{"counter-fixture.js"};
    DeoxState state{.frames = 0, .total = 9'007'199'254'740'993LL};
    CounterScript script{state, path};
    auto now = CounterScript::Clock::now();
    auto stamp = fs::file_time_type::clock::now();
    const auto frame = [&](const char* source, bool success, unsigned generation, int delta) {
        if (source) {
            std::ofstream file{path};
            file << source;
            file.close();
            std::error_code ec;
            fs::last_write_time(path, stamp += 2s, ec);
            if (!file || ec) {
                std::fputs("Cannot update test script\n", stderr);
                return false;
            }
        }
        const auto expected_frame = ++state.frames;
        const auto before = ++state.total;  // Native change before every script call.
        now += 200ms;
        const auto status = script.tick({.now = now, .deadline = CounterScript::Clock::now() + 100ms});
        if (status.has_value() != success || script.generation() != generation ||
            state.total != before + delta || state.frames != expected_frame) {
            std::fprintf(stderr, "Unexpected state at frame %llu, generation %u: %s\n",
                         static_cast<unsigned long long>(expected_frame), script.generation(),
                         status ? "no error" : status.error().c_str());
            return false;
        }
        return true;
    };

    constexpr auto initial = R"(
        function update(total, frame) {
            if (!(total instanceof BigInt64Array) || total.buffer.byteLength !== 8)
                throw Error("unexpected state exposure");
            total[0] += frame;
        }
    )";
    constexpr auto later_failure = R"(
        let calls = 0;
        function update(total) {
            total[0] += 7n;
            if (++calls === 2) throw Error("second call failed");
        }
    )";
    // A rejected edit rolls back partial writes. A timeout defers fallback to the next frame.
    if (!frame(initial, true, 1, 1) ||
        !frame(nullptr, true, 1, 2) ||
        !frame("function update(", false, 1, 3) ||
        !frame("const other = 1;", false, 1, 4) ||
        !frame("function update(t) { t[0] = 0n; throw Error('reject'); }", false, 1, 5) ||
        !frame("function update(t) { t[0] = 5n; for (;;) {} }", false, 1, 0) ||
        !frame("function update(t) { t[0] = 1n << 62n; }", false, 1, 7) ||
        !frame("async function update(t) { t[0] = 0n; }", false, 1, 8) ||
        !frame("function update() { new ArrayBuffer(32 * 1024 * 1024); }", false, 1, 9) ||
        !frame(later_failure, true, 2, 7) ||
        !frame(nullptr, false, 2, 0) ||
        !frame(nullptr, true, 2, 0) ||
        !frame("function update(t) { t[0] -= 2n; }", true, 3, -2) ||
        !frame("while (true) {}", false, 3, 0) ||
        !frame(nullptr, true, 3, -2)) {
        return 1;
    }
    const auto before = state.total;
    if (script.tick({.now = now, .deadline = CounterScript::Clock::now()}) || state.total != before ||
        !frame(nullptr, true, 3, -2)) {
        std::fputs("An expired budget should skip the update and preserve the active script\n", stderr);
        return 1;
    }
    std::puts("Shared state, reload, rollback, limits and recovery passed");
    return 0;
}
