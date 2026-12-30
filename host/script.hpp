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
    CounterScript(DeoxState& state, std::filesystem::path source);
    ~CounterScript();
    CounterScript(const CounterScript&) = delete;
    CounterScript(CounterScript&&) = delete;
    auto operator=(const CounterScript&) -> CounterScript& = delete;
    auto operator=(CounterScript&&) -> CounterScript& = delete;

    // Run once after the native update. A rejected edit still runs the old script.
    [[nodiscard]] auto tick(Clock::time_point now) -> Result<void, std::string>;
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
