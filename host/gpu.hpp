#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>

#include <webgpu/wgpu.h>

namespace deoxidene::host {

template <auto Release>
struct ReleaseHandle {
    void operator()(auto* pointer) const noexcept { Release(pointer); }
};

template <typename T, auto Release>
using Handle = std::unique_ptr<std::remove_pointer_t<T>, ReleaseHandle<Release>>;

template <auto Release, typename T>
auto adopt(T value) {
    return Handle<T, Release>{value};
}

// Keep callbacks on the thread that pumps WebGPU events.
template <typename Info>
auto event_callback(void* data) -> Info {
    return {.nextInChain = nullptr, .mode = WGPUCallbackMode_AllowProcessEvents,
            .callback = nullptr, .userdata1 = data, .userdata2 = nullptr};
}

struct SceneParams {
    float look = 1.0F;
    float petals = 9.0F;
    float twist = 2.4F;
    float speed = 0.65F;
    float hue = 0.0F;
    float orbit_radius = 0.62F;
    float orbit_speed = 0.45F;
    float follow = 0.14F;
};

struct SceneInput {
    float delta{};
    float pointer_x{};
    float pointer_y{};
    std::uint32_t viewport_width{};  // 0 means full target width.
    SceneParams params{};
};

// Both the SDL surface and the offscreen test use this pipeline.
class Gpu {
  public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::uint32_t kParticleCount = 64;
    static constexpr std::size_t kParticleStride = 16;
    static constexpr std::size_t kParticleBytes = kParticleCount * kParticleStride;
    static constexpr std::size_t kStagingSlots = 3;

    [[nodiscard]] auto initialize(WGPUSurface surface, std::filesystem::path shader = {},
                                  std::filesystem::path compute = {}) -> bool;
    [[nodiscard]] auto draw(WGPUTexture target, std::int64_t total, Clock::time_point now = Clock::now(),
                            SceneInput input = {}) -> bool;
    void reset_particles();
    [[nodiscard]] auto shader_generation() const -> unsigned { return generation_; }
    [[nodiscard]] auto compute_generation() const -> unsigned { return compute_generation_; }
    [[nodiscard]] auto staging_slot() const -> std::size_t { return staging_slot_; }
    [[nodiscard]] auto healthy() const -> bool { return !failed_.load(); }
    [[nodiscard]] auto instance() const -> WGPUInstance { return instance_.get(); }
    [[nodiscard]] auto device() const -> WGPUDevice { return device_.get(); }
    [[nodiscard]] auto queue() const -> WGPUQueue { return queue_.get(); }
    [[nodiscard]] auto particle_buffer() const -> WGPUBuffer { return storage_.at(last_output_).get(); }
    [[nodiscard]] auto format() const -> WGPUTextureFormat { return format_; }

  private:
    auto prepare_bindings() -> bool;
    auto replace_pipeline(const std::string& source) -> bool;
    auto replace_compute_pipeline(const std::string& source) -> bool;
    void poll_shaders(Clock::time_point now);
    std::filesystem::path shader_path_;
    std::filesystem::path compute_path_;
    std::optional<std::string> last_attempt_;
    std::optional<std::string> last_compute_attempt_;
    Clock::time_point started_{};
    Clock::time_point next_check_{};
    unsigned generation_{};
    unsigned compute_generation_{};
    std::size_t staging_slot_{};
    std::size_t ping_pong_{};
    std::size_t last_output_{1};
    std::atomic_bool failed_{false};
    WGPUTextureFormat format_ = WGPUTextureFormat_RGBA8UnormSrgb;
    Handle<WGPUInstance, wgpuInstanceRelease> instance_{wgpuCreateInstance(nullptr)};
    Handle<WGPUAdapter, wgpuAdapterRelease> adapter_;
    Handle<WGPUDevice, wgpuDeviceRelease> device_;
    Handle<WGPUQueue, wgpuQueueRelease> queue_;
    Handle<WGPUBuffer, wgpuBufferRelease> uniform_;
    std::array<Handle<WGPUBuffer, wgpuBufferRelease>, kStagingSlots> staging_;
    std::array<Handle<WGPUBuffer, wgpuBufferRelease>, 2> storage_;
    std::array<Handle<WGPUBindGroup, wgpuBindGroupRelease>, 2> group_;
    std::array<Handle<WGPUBindGroup, wgpuBindGroupRelease>, 2> compute_group_;
    Handle<WGPUPipelineLayout, wgpuPipelineLayoutRelease> layout_;
    Handle<WGPUPipelineLayout, wgpuPipelineLayoutRelease> compute_layout_;
    Handle<WGPURenderPipeline, wgpuRenderPipelineRelease> pipeline_;
    Handle<WGPUComputePipeline, wgpuComputePipelineRelease> compute_pipeline_;
};

}  // namespace deoxidene::host
