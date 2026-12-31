#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

#include "deoxidene/result.hpp"
#include "reload.hpp"
#ifdef DEOX_HAS_WEBGPU
#include "graphics.hpp"
#endif
#ifdef DEOX_HAS_QUICKJS
#include "script.hpp"
#endif

namespace deoxidene::host {

inline constexpr std::chrono::microseconds kFramePeriod{16'667};
inline constexpr std::chrono::microseconds kScriptBudget{10'000};

struct RuntimeConfig {
    PluginBuild plugin;
#ifdef DEOX_HAS_WEBGPU
    bool window = false;
#endif
#ifdef DEOX_HAS_QUICKJS
    std::filesystem::path script{};
    std::chrono::microseconds script_budget = kScriptBudget;
#endif
};

enum class Phase { stopped, waiting, running };
enum class LifecycleError { already_started, stopped, invalid_budget, graphics };

struct Frame {
    bool close_requested = false;
    Change change = Change::none;
    bool script_changed = false;
    std::optional<std::string> script_error;
};

struct Timings {
    using Duration = std::chrono::steady_clock::duration;
    std::uint64_t samples{};
    Duration reload{};
    Duration native{};
    Duration script{};
    Duration render{};
    std::uint64_t presented{};
    std::uint64_t skipped{};
    Duration peak_script{};
    Duration peak_frame{};
    std::uint64_t script_overruns{};
    std::uint64_t script_skips{};
    std::uint64_t frame_overruns{};
};

// Single frame thread. The runtime owns the state for the full lifetime of every borrow.
class Runtime {
  public:
    [[nodiscard]] auto initialize(RuntimeConfig config) -> Result<void, LifecycleError>;
    [[nodiscard]] auto update() -> Result<Frame, LifecycleError>;
    void shutdown() noexcept;

    [[nodiscard]] auto phase() const noexcept -> Phase { return phase_; }
    [[nodiscard]] auto state() const noexcept -> const DeoxState& { return state_; }
    [[nodiscard]] auto timings() const noexcept -> const Timings& { return timings_; }
    [[nodiscard]] auto generation() const noexcept -> unsigned { return generation_; }
    [[nodiscard]] auto script_generation() const noexcept -> unsigned { return script_generation_; }

  private:
    Phase phase_ = Phase::stopped;
    DeoxState state_{};
    Timings timings_{};
    unsigned generation_{};
    unsigned script_generation_{};
#ifdef DEOX_HAS_WEBGPU
    std::optional<Graphics> graphics_;
#endif
    std::optional<Reload> native_;
#ifdef DEOX_HAS_QUICKJS
    std::optional<CounterScript> script_;
    std::chrono::microseconds script_budget_{};
#endif
};

}  // namespace deoxidene::host
