#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>

#include "deoxidene/ownership.hpp"
#include "deoxidene/result.hpp"
#include "plugin_api.hpp"

namespace deoxidene::host {

// Frame thread only. Keep state at a stable address until the script is destroyed.
class CounterScript {
  public:
    using Clock = std::chrono::steady_clock;
    struct Window {
        Clock::time_point now;
        Clock::time_point deadline;
    };
    CounterScript(DeoxState& state, std::filesystem::path source);
    ~CounterScript();
    CounterScript(const CounterScript&) = delete;
    CounterScript(CounterScript&&) = delete;
    auto operator=(const CounterScript&) -> CounterScript& = delete;
    auto operator=(CounterScript&&) -> CounterScript& = delete;

    // Loading, candidate validation and fallback share a single deadline.
    [[nodiscard]] auto tick(Window window) -> Result<void, std::string>;
    [[nodiscard]] auto generation() const noexcept -> unsigned { return generation_; }

  private:
    struct Engine;
    DeoxState& state_;
    std::filesystem::path source_;
    std::optional<std::filesystem::file_time_type> seen_;
    Clock::time_point next_poll_{};
    Box<Engine> active_;
    unsigned generation_ = 0;
};

}  // namespace deoxidene::host
