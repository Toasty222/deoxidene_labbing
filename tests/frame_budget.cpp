#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <new>
#include <string_view>
#include <vector>

#include "deoxidene/arena.hpp"
#include "deoxidene/jobs.hpp"
#include "deoxidene/pool.hpp"

auto allocation_count() noexcept -> std::size_t;

namespace {

constexpr std::size_t kElements = 1024;
constexpr int kFrames = 300;

struct Simulation {
    deoxidene::Arena scratch{kElements * sizeof(int)};
    deoxidene::Pool<std::vector<int>> buffers{1};
    deoxidene::JobSystem jobs{2};

    auto update(int frame, bool inject) -> bool {
        scratch.reset();
        const auto values = scratch.allocate<int>(kElements);
        const auto handle = buffers.acquire();
        if (!values || !handle) {
            return false;
        }
        auto& output = buffers[*handle];
        output.resize(kElements);  // The warm-up frame reserves this storage.
        std::ranges::fill(*values, frame);
        jobs.parallel_for(kElements, 32, [&](std::size_t begin, std::size_t end) {
            if (inject && begin == 0) {
                // Explicit call keeps the probe observable in optimized builds.
                ::operator delete(::operator new(sizeof(int)));
            }
            for (auto i = begin; i < end; ++i) {
                output[i] = (*values)[i] * 2;
            }
        });
        const bool correct = std::ranges::all_of(output, [frame](int value) { return value == frame * 2; });
        output.clear();
        return buffers.release(*handle).has_value() && correct;
    }
};

}  // namespace

auto main(int argc, char** argv) -> int {
    const bool inject = argc == 2 && std::string_view{argv[1]} == "--inject-allocation";
    Simulation simulation;
    if (!simulation.update(0, false)) {
        std::fputs("Warm-up failed\n", stderr);
        return 1;
    }
    for (int frame = 1; frame <= kFrames; ++frame) {
        const auto before = allocation_count();
        const bool correct = simulation.update(frame, inject && frame == 1);
        const auto count = allocation_count() - before;
        if (count != 0) {
            std::fprintf(stderr, "Frame %d exceeded budget: %zu allocation(s), expected 0\n", frame, count);
            return 1;
        }
        if (!correct) {
            std::fprintf(stderr, "Frame %d failed its output or storage checks\n", frame);
            return 1;
        }
    }
    std::printf("%d frames passed with zero C++ heap allocations\n", kFrames);
    return 0;
}
