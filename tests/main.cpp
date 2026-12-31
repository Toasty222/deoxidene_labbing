#include <algorithm>
#include <atomic>
#include <cstdio>
#include <limits>
#include <random>
#include <vector>

#include "deoxidene/arena.hpp"
#include "deoxidene/containers.hpp"
#include "deoxidene/jobs.hpp"
#include "deoxidene/ownership.hpp"
#include "deoxidene/parse.hpp"
#include "deoxidene/pool.hpp"

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        ++failures;
        std::fprintf(stderr, "FAILED: %s\n", what);
    }
}

void test_parse() {
    using deoxidene::ParseError;
    using deoxidene::parse_positive_int;
    check(parse_positive_int("42").value() == 42, "parse 42");
    check(parse_positive_int("2147483647").value() == 2147483647, "parse INT_MAX");
    check(parse_positive_int("2147483648").error() == ParseError::kOverflow, "overflow");
    check(parse_positive_int("").error() == ParseError::kEmpty, "empty");
    check(parse_positive_int("-1").error() == ParseError::kNotNumeric, "negative");
    check(parse_positive_int("+1").error() == ParseError::kNotNumeric, "plus sign");
    check(parse_positive_int("12a").error() == ParseError::kNotNumeric, "trailing junk");
}

void test_small_vec() {
    deoxidene::SmallVec<int, 4> inline_only;
    inline_only.push_back(1);
    inline_only.push_back(2);
    check(inline_only.size() == 2 && inline_only.front() == 1 && inline_only.back() == 2, "inline storage");

    deoxidene::SmallVec<int, 4> spilled;
    for (int i = 0; i < 10; ++i) {
        spilled.push_back(i * 3);
    }
    bool ordered = spilled.size() == 10;
    for (int i = 0; ordered && i < 10; ++i) {
        ordered = spilled[static_cast<std::size_t>(i)] == i * 3;
    }
    check(ordered && spilled.back() == 27, "spill keeps order");
}

void test_pointers() {
    int value = 9;
    deoxidene::NotNull<int*> pointer{&value};
    check(*pointer == 9 && pointer.get() == &value, "NotNull dereference");
    auto boxed = deoxidene::make_box<int>(7);
    check(*boxed == 7, "make_box");
}

void test_arena() {
    deoxidene::Arena arena{256};
    const auto small = arena.allocate<char>(1);
    const auto wide = arena.allocate<double>(1);
    check(small.has_value() && wide.has_value() && arena.used() == 16, "arena aligns to alignof(double)");
    const auto too_big = arena.allocate<double>(64);
    check(!too_big.has_value() && too_big.error() == deoxidene::ArenaError::kExhausted, "arena reports exhaustion");
    arena.reset();
    const auto again = arena.allocate<char>(1);
    check(again.has_value() && again->data() == small->data(), "arena reuses its storage after reset");
    const auto zeroed = arena.allocate<int>(4);
    check(zeroed.has_value() && (*zeroed)[3] == 0, "arena value-initializes");

    deoxidene::Arena tiny{1};
    check(tiny.allocate<char>(1).has_value(), "exact fit fills arena");
    const auto empty = tiny.allocate<char>(0);
    check(empty && empty->empty() && tiny.used() == 1, "empty allocation works in a full arena");
    tiny.reset();
    const auto oversized = tiny.allocate<int>(std::numeric_limits<std::size_t>::max() / sizeof(int) + 1);
    check(!oversized && oversized.error() == deoxidene::ArenaError::kExhausted && tiny.used() == 0,
          "arena rejects byte count overflow without consuming storage");
}

void test_pool() {
    using Pool = deoxidene::Pool<int>;
    Pool empty{0};
    check(!empty.acquire() && !empty.release({}) && empty.in_use() == 0, "zero-capacity pool");

    Pool pool{2};
    const Pool& view = pool;
    check(!pool.release({}) && !pool.get({}), "default handle cannot access a free slot");
    const auto first = pool.acquire();
    const auto second = pool.acquire();
    check(first && second && first->index != second->index, "pool hands out distinct slots");
    if (!first || !second) {
        return;
    }
    check(!pool.acquire().has_value() && pool.in_use() == 2, "pool reports exhaustion");
    const Pool::Handle outside{.index = pool.capacity(), .generation = first->generation};
    check(!pool.get(outside) && !pool.release(outside), "reject out-of-range handle");
    pool[*first] = 5;
    pool[*second] = 7;
    check(pool.release(*first).has_value(), "release live handle");
    const auto duplicate = pool.release(*first);
    check(!duplicate && duplicate.error() == deoxidene::PoolError::kInvalidHandle &&
              pool.in_use() == 1 && !view.get(*first),
          "duplicate release rejected while another slot is live");
    const auto reused = pool.acquire();
    check(reused && reused->index == first->index && *reused != *first && pool[*reused] == 5,
          "reacquiring preserves storage and changes the generation");
    check(!pool.get(*first) && !pool.release(*first), "stale handle rejected after reuse");
    check(reused && view.get(*reused) && pool[*second] == 7 && pool.in_use() == 2 && !pool.acquire(),
          "invalid releases cannot return a live slot to the free list");
}

void test_pool_sequences() {
    using Pool = deoxidene::Pool<int>;
    Pool pool{8};
    std::vector<Pool::Handle> live;
    std::vector<Pool::Handle> retired;
    std::mt19937 random{42};  // NOLINT(bugprone-random-generator-seed) -- deterministic test sequence

    for (int step = 0; step < 10'000; ++step) {
        if (live.empty() || random() % 2 == 0) {
            const auto handle = pool.acquire();
            check(handle.has_value() == (live.size() < pool.capacity()), "pool exhaustion matches model");
            if (handle) {
                check(std::ranges::none_of(live, [&](auto other) { return other.index == handle->index; }),
                      "live slots are unique");
                live.push_back(*handle);
            }
        } else {
            auto& handle = live[random() % live.size()];
            check(pool.release(handle).has_value(), "live handle can be released");
            retired.push_back(handle);
            handle = live.back();
            live.pop_back();
        }
        if (!retired.empty()) {
            const auto stale = retired[random() % retired.size()];
            check(!pool.get(stale) && !pool.release(stale), "retired handles stay invalid");
        }
        check(pool.in_use() == live.size() &&
                  std::ranges::all_of(live, [&](auto handle) { return pool.get(handle) != nullptr; }),
              "pool membership matches model");
    }
}

void test_jobs() {
    deoxidene::JobSystem jobs{3};
    std::vector<int> touched(10000, 0);
    jobs.parallel_for(touched.size(), 97, [&touched](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) {
            ++touched[i];
        }
    });
    check(std::ranges::all_of(touched, [](int count) { return count == 1; }), "parallel_for covers each index once");

    std::atomic<std::size_t> total{0};
    for (int round = 0; round < 200; ++round) {
        jobs.parallel_for(1000, 16, [&total](std::size_t begin, std::size_t end) { total += end - begin; });
    }
    check(total.load() == 200'000, "repeated batches reuse the workers");

    deoxidene::JobSystem serial{0};
    std::size_t serial_total = 0;
    serial.parallel_for(100, 7, [&serial_total](std::size_t begin, std::size_t end) { serial_total += end - begin; });
    check(serial_total == 100, "zero workers run on the caller");

    bool called = false;
    jobs.parallel_for(0, 1, [&called](std::size_t, std::size_t) { called = true; });
    check(!called, "empty range is a no-op");

    constexpr auto maximum = std::numeric_limits<std::size_t>::max();
    std::atomic<unsigned> calls{};
    std::atomic<bool> valid{true};
    jobs.parallel_for(2, maximum, [&](std::size_t begin, std::size_t end) {
        ++calls;
        if (begin != 0 || end != 2) {
            valid = false;
        }
    });
    check(calls == 1 && valid, "oversized chunk covers the range once");

    constexpr auto split = maximum / 2 + 1;
    std::atomic<unsigned> first{};
    std::atomic<unsigned> last{};
    calls = 0;
    jobs.parallel_for(maximum, split, [&](std::size_t begin, std::size_t end) {
        ++calls;
        if (begin == 0 && end == split) {
            ++first;
        }
        if (begin == split && end == maximum) {
            ++last;
        }
    });
    check(calls == 2 && first == 1 && last == 1, "final partial chunk stops at SIZE_MAX");

    const std::size_t cpus = deoxidene::JobSystem::available_cpus();
    const std::size_t hardware = std::thread::hardware_concurrency();
    const std::size_t expected_default = cpus > 1 ? cpus - 1 : 0;
    check(hardware == 0 || cpus <= hardware, "available_cpus does not exceed hardware_concurrency");
    check(deoxidene::JobSystem::default_workers() == expected_default,
          "default_workers leaves one core for the caller");
    deoxidene::JobSystem default_jobs;
    check(default_jobs.worker_count() == expected_default, "default JobSystem matches default_workers");
    deoxidene::JobSystem two_jobs{2};
    check(two_jobs.worker_count() == 2, "explicit worker count is honored");
    check(serial.worker_count() == 0, "zero worker count is honored");
}

}  // namespace

auto main() -> int {  // NOLINT(bugprone-exception-escape) -- abort on unexpected test OOM
    test_parse();
    test_small_vec();
    test_pointers();
    test_arena();
    test_pool();
    test_pool_sequences();
    test_jobs();
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::puts("all checks passed");
    return 0;
}
