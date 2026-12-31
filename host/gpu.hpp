#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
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

// Both the SDL surface and the offscreen test use this pipeline.
class Gpu {
  public:
    [[nodiscard]] auto initialize(WGPUSurface surface) -> bool;
    [[nodiscard]] auto draw(WGPUTexture target, std::int64_t total) -> bool;
    [[nodiscard]] auto healthy() const -> bool { return !failed_.load(); }
    [[nodiscard]] auto instance() const -> WGPUInstance { return instance_.get(); }
    [[nodiscard]] auto device() const -> WGPUDevice { return device_.get(); }
    [[nodiscard]] auto queue() const -> WGPUQueue { return queue_.get(); }
    [[nodiscard]] auto format() const -> WGPUTextureFormat { return format_; }

  private:
    auto prepare_pipeline() -> bool;
    std::atomic_bool failed_{false};
    WGPUTextureFormat format_ = WGPUTextureFormat_RGBA8UnormSrgb;
    Handle<WGPUInstance, wgpuInstanceRelease> instance_{wgpuCreateInstance(nullptr)};
    Handle<WGPUAdapter, wgpuAdapterRelease> adapter_;
    Handle<WGPUDevice, wgpuDeviceRelease> device_;
    Handle<WGPUQueue, wgpuQueueRelease> queue_;
    Handle<WGPURenderPipeline, wgpuRenderPipelineRelease> pipeline_;
    Handle<WGPUBuffer, wgpuBufferRelease> uniform_;
    Handle<WGPUBindGroup, wgpuBindGroupRelease> group_;
};

}  // namespace deoxidene::host
