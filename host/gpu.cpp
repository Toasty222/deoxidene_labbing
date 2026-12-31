#include "gpu.hpp"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <iterator>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <thread>

namespace deoxidene::host {
namespace {

auto text(WGPUStringView message) -> std::string_view {
    if (!message.data) {
        return {};
    }
    return message.length == WGPU_STRLEN ? std::string_view{message.data}
                                         : std::string_view{message.data, message.length};
}

// AllowProcessEvents delivers the callback on this thread during startup.
template <typename T>
struct Request {
    T value{};
    bool complete = false;

    void finish(T handle, WGPUStringView message) {
        value = handle;
        if (!handle) {
            std::cerr << "WebGPU request failed: " << text(message) << '\n';
        }
        complete = true;
    }

    auto wait(WGPUInstance instance) -> T {
        while (!complete) {
            wgpuInstanceProcessEvents(instance);
            std::this_thread::yield();
        }
        return value;
    }
};

struct Uniforms {
    float width;
    float height;
    float angle;
    float srgb;
};

auto is_srgb(WGPUTextureFormat format) -> bool {
    return format == WGPUTextureFormat_BGRA8UnormSrgb || format == WGPUTextureFormat_RGBA8UnormSrgb;
}

}  // namespace

auto Gpu::initialize(WGPUSurface surface) -> bool {
    if (!instance_) {
        std::cerr << "Cannot create a WebGPU instance\n";
        return false;
    }
    Request<WGPUAdapter> adapter;
    auto options = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
    options.compatibleSurface = surface;
    auto request = event_callback<WGPURequestAdapterCallbackInfo>(&adapter);
    request.callback = [](WGPURequestAdapterStatus status, WGPUAdapter handle, WGPUStringView message,
                          void* data, void*) {
        static_cast<Request<WGPUAdapter>*>(data)->finish(
            status == WGPURequestAdapterStatus_Success ? handle : nullptr, message);
    };
    wgpuInstanceRequestAdapter(instance(), &options, request);
    adapter_.reset(adapter.wait(instance()));
    if (!adapter_) {
        return false;
    }
    WGPUAdapterInfo info{.nextInChain = nullptr, .vendor = {}, .architecture = {}, .device = {},
                         .description = {}, .backendType = WGPUBackendType_Undefined,
                         .adapterType = WGPUAdapterType_Unknown, .vendorID = 0, .deviceID = 0,
                         .subgroupMinSize = 0, .subgroupMaxSize = 0};
    if (wgpuAdapterGetInfo(adapter_.get(), &info) == WGPUStatus_Success) {
        std::cout << "WebGPU adapter: " << text(info.device) << '\n';
        wgpuAdapterInfoFreeMembers(info);
    }
    if (surface) {
        auto caps = WGPU_SURFACE_CAPABILITIES_INIT;
        if (wgpuSurfaceGetCapabilities(surface, adapter_.get(), &caps) != WGPUStatus_Success) {
            return false;
        }
        const std::span formats{caps.formats, caps.formatCount};
        const auto preferred = std::ranges::find_if(formats, is_srgb);
        format_ = formats.empty() ? WGPUTextureFormat_Undefined :
                  preferred == formats.end() ? formats.front() : *preferred;
        wgpuSurfaceCapabilitiesFreeMembers(caps);
        if (format_ == WGPUTextureFormat_Undefined) {
            return false;
        }
    }

    WGPUDeviceDescriptor desc{
        .nextInChain = nullptr, .label = WGPU_STRING_VIEW_INIT,
        .requiredFeatureCount = 0, .requiredFeatures = nullptr, .requiredLimits = nullptr,
        .defaultQueue = WGPU_QUEUE_DESCRIPTOR_INIT,
        .deviceLostCallbackInfo = event_callback<WGPUDeviceLostCallbackInfo>(this),
        .uncapturedErrorCallbackInfo = WGPU_UNCAPTURED_ERROR_CALLBACK_INFO_INIT};
    desc.uncapturedErrorCallbackInfo.userdata1 = this;
    desc.uncapturedErrorCallbackInfo.callback = [](const WGPUDevice*, WGPUErrorType, WGPUStringView message,
                                                   void* data, void*) {
        static_cast<Gpu*>(data)->failed_ = true;
        std::cerr << "WebGPU error: " << text(message) << '\n';
    };
    desc.deviceLostCallbackInfo.callback = [](const WGPUDevice*, WGPUDeviceLostReason reason,
                                              WGPUStringView message, void* data, void*) {
        if (reason != WGPUDeviceLostReason_Destroyed && reason != WGPUDeviceLostReason_CallbackCancelled) {
            static_cast<Gpu*>(data)->failed_ = true;
            std::cerr << "WebGPU device lost: " << text(message) << '\n';
        }
    };
    Request<WGPUDevice> device_request;
    auto ready = event_callback<WGPURequestDeviceCallbackInfo>(&device_request);
    ready.callback = [](WGPURequestDeviceStatus status, WGPUDevice handle, WGPUStringView message,
                        void* data, void*) {
        static_cast<Request<WGPUDevice>*>(data)->finish(
            status == WGPURequestDeviceStatus_Success ? handle : nullptr, message);
    };
    wgpuAdapterRequestDevice(adapter_.get(), &desc, ready);
    device_.reset(device_request.wait(instance()));
    if (!device_) {
        return false;
    }
    queue_.reset(wgpuDeviceGetQueue(device()));
    return queue_ && prepare_pipeline();
}

auto Gpu::prepare_pipeline() -> bool {
    std::ifstream file{DEOX_SHADER};
    if (!file) {
        std::cerr << "Cannot read " << DEOX_SHADER << '\n';
        return false;
    }
    const std::string source{std::istreambuf_iterator<char>{file}, {}};
    auto wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = {.data = source.data(), .length = source.size()};
    auto shader_desc = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    shader_desc.nextInChain = &wgsl.chain;
    auto shader = adopt<wgpuShaderModuleRelease>(wgpuDeviceCreateShaderModule(device(), &shader_desc));
    if (!shader || !healthy()) {
        return false;
    }
    auto target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = format_;
    auto fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.module = shader.get();
    fragment.entryPoint = {.data = "fragment_main", .length = WGPU_STRLEN};
    fragment.targetCount = 1;
    fragment.targets = &target;
    auto pipeline = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    pipeline.vertex.module = shader.get();
    pipeline.vertex.entryPoint = {.data = "vertex_main", .length = WGPU_STRLEN};
    pipeline.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    pipeline.fragment = &fragment;
    pipeline_.reset(wgpuDeviceCreateRenderPipeline(device(), &pipeline));
    if (!pipeline_ || !healthy()) {
        return false;
    }
    auto buffer = WGPU_BUFFER_DESCRIPTOR_INIT;
    buffer.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
    buffer.size = sizeof(Uniforms);
    uniform_.reset(wgpuDeviceCreateBuffer(device(), &buffer));
    auto layout = adopt<wgpuBindGroupLayoutRelease>(wgpuRenderPipelineGetBindGroupLayout(pipeline_.get(), 0));
    if (!uniform_ || !layout || !healthy()) {
        return false;
    }
    auto entry = WGPU_BIND_GROUP_ENTRY_INIT;
    entry.buffer = uniform_.get();
    entry.size = sizeof(Uniforms);
    auto group = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    group.layout = layout.get();
    group.entryCount = 1;
    group.entries = &entry;
    group_.reset(wgpuDeviceCreateBindGroup(device(), &group));
    return group_ && healthy();
}

auto Gpu::draw(WGPUTexture target, std::int64_t total) -> bool {
    constexpr int steps_per_turn = 720;
    const Uniforms uniforms{
        .width = static_cast<float>(wgpuTextureGetWidth(target)),
        .height = static_cast<float>(wgpuTextureGetHeight(target)),
        .angle = static_cast<float>(total % steps_per_turn) * (2 * std::numbers::pi_v<float> / steps_per_turn),
        .srgb = is_srgb(format_) ? 1.0F : 0.0F};
    wgpuQueueWriteBuffer(queue(), uniform_.get(), 0, &uniforms, sizeof(uniforms));
    auto view = adopt<wgpuTextureViewRelease>(wgpuTextureCreateView(target, nullptr));
    auto encoder = adopt<wgpuCommandEncoderRelease>(wgpuDeviceCreateCommandEncoder(device(), nullptr));
    if (!view || !encoder || !healthy()) {
        return false;
    }
    auto color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    color.view = view.get();
    color.loadOp = WGPULoadOp_Clear;
    color.storeOp = WGPUStoreOp_Store;
    color.clearValue.a = 1;
    auto pass_desc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    pass_desc.colorAttachmentCount = 1;
    pass_desc.colorAttachments = &color;
    auto pass = adopt<wgpuRenderPassEncoderRelease>(wgpuCommandEncoderBeginRenderPass(encoder.get(), &pass_desc));
    if (!pass) {
        return false;
    }
    wgpuRenderPassEncoderSetPipeline(pass.get(), pipeline_.get());
    wgpuRenderPassEncoderSetBindGroup(pass.get(), 0, group_.get(), 0, nullptr);
    constexpr unsigned kBackgroundAndTriangleVertices = 6;
    wgpuRenderPassEncoderDraw(pass.get(), kBackgroundAndTriangleVertices, 1, 0, 0);
    wgpuRenderPassEncoderEnd(pass.get());
    auto commands = adopt<wgpuCommandBufferRelease>(wgpuCommandEncoderFinish(encoder.get(), nullptr));
    if (!commands || !healthy()) {
        return false;
    }
    const auto command = commands.get();
    wgpuQueueSubmit(queue(), 1, &command);
    return healthy();
}

}  // namespace deoxidene::host
