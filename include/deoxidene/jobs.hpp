#pragma once

#include <algorithm>
#include <atomic>
#include <concepts>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <type_traits>
#include <vector>

#if defined(__linux__)
#include <sched.h>
#endif

namespace deoxidene {

class JobSystem {
  public:
    static auto available_cpus() noexcept -> std::size_t {
        const std::size_t hardware = std::thread::hardware_concurrency();
#if defined(__linux__)
        cpu_set_t set{};
        if (sched_getaffinity(0, sizeof(set), &set) == 0) {
            const int count = CPU_COUNT(&set);
            if (count > 0) {
                const auto affinity = static_cast<std::size_t>(count);
                return hardware > 0 ? std::min(hardware, affinity) : affinity;
            }
        }
#endif
        return hardware;
    }

    static auto default_workers() noexcept -> std::size_t {
        const std::size_t cpus = available_cpus();
        return cpus > 1 ? cpus - 1 : 0;
    }

    [[nodiscard]] auto worker_count() const noexcept -> std::size_t {
        return threads_.size();
    }

    explicit JobSystem(std::size_t workers = default_workers()) {
        threads_.reserve(workers);
        for (std::size_t i = 0; i < workers; ++i) {
            threads_.emplace_back([this] { worker_loop(); });
        }
    }

    ~JobSystem() {
        {
            const std::scoped_lock lock{mutex_};
            stop_ = true;
        }
        wake_.notify_all();
        for (std::thread& thread : threads_) {
            thread.join();
        }
    }

    JobSystem(const JobSystem&) = delete;
    auto operator=(const JobSystem&) -> JobSystem& = delete;
    JobSystem(JobSystem&&) = delete;
    auto operator=(JobSystem&&) -> JobSystem& = delete;

    template <typename Body>
        requires std::invocable<const Body&, std::size_t, std::size_t>
    void parallel_for(std::size_t count, std::size_t chunk, const Body& body) {
        if (count == 0) {
            return;
        }
        chunk = std::max<std::size_t>(chunk, 1);
        if (count <= chunk || threads_.empty()) {
            body(std::size_t{0}, count);
            return;
        }

        Batch batch{
            .run = [](const void* context, std::size_t begin, std::size_t end) {
                (*static_cast<const Body*>(context))(begin, end);
            },
            .context = std::addressof(body),
            .count = count,
            .chunk = chunk,
        };

        const std::scoped_lock submit{submit_};
        {
            const std::scoped_lock lock{mutex_};
            current_ = &batch;
            ++generation_;
        }
        wake_.notify_all();
        run_chunks(batch);

        std::unique_lock lock{mutex_};
        // The caller has exhausted the range. Only already active workers can still be running a chunk.
        done_.wait(lock, [&] { return batch.active_threads == 0; });
        current_ = nullptr;
    }

  private:
    using Run = void (*)(const void*, std::size_t, std::size_t);

    struct Batch {
        Run run;
        const void* context;
        std::size_t count;
        std::size_t chunk;
        std::atomic<std::size_t> next_begin{0};
        std::size_t active_threads = 0;
    };

    void run_chunks(Batch& batch) {
        auto begin = batch.next_begin.load(std::memory_order_relaxed);
        while (begin < batch.count) {
            // Clamp before advancing so even a range ending at SIZE_MAX cannot wrap.
            const auto end = begin + std::min(batch.chunk, batch.count - begin);
            if (batch.next_begin.compare_exchange_weak(begin, end, std::memory_order_relaxed)) {
                batch.run(batch.context, begin, end);
                begin = end;
            }
        }
    }

    void worker_loop() {
        std::uint64_t seen = 0;
        for (;;) {
            std::unique_lock lock{mutex_};
            wake_.wait(lock, [&] { return stop_ || (current_ != nullptr && generation_ != seen); });
            if (stop_) {
                return;
            }
            seen = generation_;
            Batch& batch = *current_;
            ++batch.active_threads;
            lock.unlock();

            run_chunks(batch);

            lock.lock();
            --batch.active_threads;
            lock.unlock();
            done_.notify_all();
        }
    }

    std::mutex submit_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable done_;
    Batch* current_ = nullptr;
    std::uint64_t generation_ = 0;
    bool stop_ = false;
    std::vector<std::thread> threads_;
};

}  // namespace deoxidene
