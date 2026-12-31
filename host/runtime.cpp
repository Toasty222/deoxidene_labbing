#include "runtime.hpp"

#include <algorithm>
#include <utility>

namespace deoxidene::host {

auto Runtime::initialize(RuntimeConfig config) -> Result<void, LifecycleError> {
    if (phase_ != Phase::stopped) {
        return Fail(LifecycleError::already_started);
    }
#ifdef DEOX_HAS_QUICKJS
    if (config.script_budget.count() <= 0 || config.script_budget > kFramePeriod) {
        return Fail(LifecycleError::invalid_budget);
    }
#endif
#ifdef DEOX_HAS_WEBGPU
    if (config.window && !graphics_.emplace().initialize()) {
        graphics_.reset();
        return Fail(LifecycleError::graphics);
    }
#endif
    state_ = {};
    timings_ = {};
    generation_ = 0;
    script_generation_ = 0;
    native_.emplace(std::move(config.plugin));
#ifdef DEOX_HAS_QUICKJS
    if (!config.script.empty()) {
        script_budget_ = config.script_budget;
        script_.emplace(state_, std::move(config.script));
    }
#endif
    phase_ = Phase::waiting;
    return {};
}

auto Runtime::update() -> Result<Frame, LifecycleError> {
    if (!native_) {
        return Fail<LifecycleError, Frame>(LifecycleError::stopped);
    }
    using Clock = std::chrono::steady_clock;
    Frame frame;
#ifdef DEOX_HAS_WEBGPU
    if (graphics_ && graphics_->poll_close()) {
        frame.close_requested = true;
        return frame;
    }
#endif
    const auto start = Clock::now();
    frame.change = native_->poll();
    if (frame.change == Change::activated) {
        ++generation_;
        phase_ = Phase::running;
    }
    if (phase_ == Phase::waiting) {
        return frame;
    }

    const auto native_start = Clock::now();
    ++state_.frames;
    native_->update(state_);
    const auto native_end = Clock::now();
    auto end = native_end;
#ifdef DEOX_HAS_QUICKJS
    if (script_ && native_end >= start + kFramePeriod) {
        ++timings_.script_skips;
        frame.script_error = "Skipped script because the native update consumed the frame";
    } else if (script_) {
        const auto deadline = std::min(start + kFramePeriod, native_end + script_budget_);
        auto result = script_->tick({.now = native_end, .deadline = deadline});
        if (!result) {
            frame.script_error = std::move(result.error());
        }
        frame.script_changed = script_generation_ != script_->generation();
        script_generation_ = script_->generation();
        end = Clock::now();
        if (end >= deadline) {
            ++timings_.script_overruns;
        }
    }
#endif
    const auto script_end = end;
#ifdef DEOX_HAS_WEBGPU
    if (graphics_) {
#ifdef DEOX_HAS_QUICKJS
        const std::optional<unsigned> script_gen = script_ ? std::optional{script_generation_} : std::nullopt;
#else
        const std::optional<unsigned> script_gen = std::nullopt;
#endif
        graphics_->set_status(generation_, script_gen);
        switch (graphics_->present(state_.total)) {
            case Present::shown:
                ++timings_.presented;
                break;
            case Present::skipped:
                ++timings_.skipped;
                break;
            case Present::failed:
                return Fail<LifecycleError, Frame>(LifecycleError::graphics);
        }
        end = Clock::now();
    }
#endif
    ++timings_.samples;
    timings_.reload += native_start - start;
    timings_.native += native_end - native_start;
    timings_.script += script_end - native_end;
    timings_.render += end - script_end;
    timings_.peak_script = std::max(timings_.peak_script, script_end - native_end);
    timings_.peak_frame = std::max(timings_.peak_frame, end - start);
    if (end - start > kFramePeriod) {
        ++timings_.frame_overruns;
    }
    return frame;
}

void Runtime::shutdown() noexcept {
#ifdef DEOX_HAS_QUICKJS
    script_.reset();
#endif
    native_.reset();
#ifdef DEOX_HAS_WEBGPU
    graphics_.reset();
#endif
    phase_ = Phase::stopped;
}

}  // namespace deoxidene::host
