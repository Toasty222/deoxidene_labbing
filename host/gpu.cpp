#include "gpu.hpp"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <SDL3/SDL_stdinc.h>

namespace deoxidene::host {
namespace {

auto text(WGPUStringView message) -> std::string_view {
    if (!message.data) {
        return {};
    }
    return message.length == WGPU_STRLEN ? std::string_view{message.data}
                                         : std::string_view{message.data, message.length};
}

// AllowProcessEvents delivers the callback on the device thread.
template <typename T>
struct Request {
    T value{};
    bool complete = false;

    void finish(T handle, WGPUStringView message) {
        value = handle;
        if (!handle) {
            std::cerr << "WebGPU: " << text(message) << '\n';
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

constexpr std::size_t kUniformBytes = 32;
constexpr std::chrono::milliseconds kPollInterval{100};

struct Uniforms {
    float width{};
    float height{};
    float angle{};
    float srgb{};
    float time{};
    float delta{};
    float pointer_x{};
    float pointer_y{};
};
static_assert(sizeof(Uniforms) == kUniformBytes);

// A rejected edit must never reach the device-wide fatal error callback.
auto validation_passed(WGPUDevice device, WGPUInstance instance) -> bool {
    Request<bool> result;
    auto done = event_callback<WGPUPopErrorScopeCallbackInfo>(&result);
    done.callback = [](WGPUPopErrorScopeStatus status, WGPUErrorType type, WGPUStringView message,
                       void* data, void*) {
        static_cast<Request<bool>*>(data)->finish(
            status == WGPUPopErrorScopeStatus_Success && type == WGPUErrorType_NoError, message);
    };
    wgpuDevicePopErrorScope(device, done);
    return result.wait(instance);
}

auto read_shader(const std::filesystem::path& path) -> std::optional<std::string> {
    constexpr std::streamoff max_bytes = 1'048'576;
    std::ifstream file{path, std::ios::binary | std::ios::ate};
    const std::streamoff size = file.tellg();
    if (size <= 0 || size > max_bytes) {
        return std::nullopt;
    }
    std::string source(static_cast<std::size_t>(size), '\0');
    if (!file.seekg(0).read(source.data(), size)) {
        return std::nullopt;
    }
    return source;
}

auto is_srgb(WGPUTextureFormat format) -> bool {
    return format == WGPUTextureFormat_BGRA8UnormSrgb || format == WGPUTextureFormat_RGBA8UnormSrgb;
}

}  // namespace

auto Gpu::initialize(WGPUSurface surface, std::filesystem::path shader) -> bool {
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
    if (!queue_ || !prepare_bindings()) {
        return false;
    }
    shader_path_ = shader.empty() ? std::filesystem::path{DEOX_SHADER} : std::move(shader);
    std::cout << "Watching " << shader_path_ << '\n';
    started_ = Clock::now();
    poll_shader(started_);
    return pipeline_ && healthy();
}

void Gpu::poll_shader(Clock::time_point now) {
    if (now < next_check_) {
        return;
    }
    next_check_ = now + kPollInterval;
    // Compare contents so atomic saves and rapid edits with the same timestamp work.
    auto source = read_shader(shader_path_);
    if (source == last_attempt_ && pipeline_) {
        return;
    }
    last_attempt_ = std::move(source);
    if (!last_attempt_) {
        std::cerr << "Cannot read shader (missing, empty or over 1 MiB): " << shader_path_ << '\n';
    } else if (replace_pipeline(*last_attempt_)) {
        ++generation_;
        std::cout << "Activated " << shader_path_.filename().string() << " generation " << generation_ << '\n'
                  << std::flush;
        return;
    }
    if (pipeline_) {
        std::cerr << "Keeping shader generation " << generation_ << ". Save a valid edit to retry.\n";
    }
}

auto Gpu::replace_pipeline(const std::string& source) -> bool {
    const char* cursor = source.data();
    auto remaining = source.size();
    while (remaining != 0) {
        const auto codepoint = SDL_StepUTF8(&cursor, &remaining);
        if (codepoint == 0 || codepoint == SDL_INVALID_UNICODE_CODEPOINT) {
            std::cerr << "Expected WGSL text encoded as UTF-8\n";
            return false;
        }
    }
    auto wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = {.data = source.data(), .length = source.size()};
    auto shader_desc = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    shader_desc.nextInChain = &wgsl.chain;
    wgpuDevicePushErrorScope(device(), WGPUErrorFilter_Validation);
    auto shader = adopt<wgpuShaderModuleRelease>(wgpuDeviceCreateShaderModule(device(), &shader_desc));
    if (!validation_passed(device(), instance()) || !shader || !healthy()) {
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
    pipeline.layout = layout_.get();
    pipeline.vertex.module = shader.get();
    pipeline.vertex.entryPoint = {.data = "vertex_main", .length = WGPU_STRLEN};
    pipeline.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    pipeline.fragment = &fragment;
    wgpuDevicePushErrorScope(device(), WGPUErrorFilter_Validation);
    auto candidate = adopt<wgpuRenderPipelineRelease>(wgpuDeviceCreateRenderPipeline(device(), &pipeline));
    if (!validation_passed(device(), instance()) || !candidate || !healthy()) {
        return false;
    }
    pipeline_ = std::move(candidate);
    return true;
}

auto Gpu::prepare_bindings() -> bool {
    // Keep the host contract fixed. An incompatible shader fails at pipeline creation, before drawing.
    auto binding = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    binding.visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    binding.buffer.type = WGPUBufferBindingType_Uniform;
    binding.buffer.minBindingSize = sizeof(Uniforms);
    auto bindings = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    bindings.entryCount = 1;
    bindings.entries = &binding;
    auto layout = adopt<wgpuBindGroupLayoutRelease>(wgpuDeviceCreateBindGroupLayout(device(), &bindings));
    if (!layout || !healthy()) {
        return false;
    }
    const auto group_layout = layout.get();
    auto descriptor = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    descriptor.bindGroupLayoutCount = 1;
    descriptor.bindGroupLayouts = &group_layout;
    layout_.reset(wgpuDeviceCreatePipelineLayout(device(), &descriptor));
    if (!layout_ || !healthy()) {
        return false;
    }
    auto buffer = WGPU_BUFFER_DESCRIPTOR_INIT;
    buffer.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
    buffer.size = sizeof(Uniforms);
    uniform_.reset(wgpuDeviceCreateBuffer(device(), &buffer));
    if (!uniform_ || !healthy()) {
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

auto Gpu::draw(WGPUTexture target, std::int64_t total, Clock::time_point now, SceneInput input) -> bool {
    poll_shader(now);
    if (!pipeline_ || !healthy()) {
        return false;
    }
    constexpr int steps_per_turn = 720;
    const Uniforms uniforms{
        .width = static_cast<float>(wgpuTextureGetWidth(target)),
        .height = static_cast<float>(wgpuTextureGetHeight(target)),
        .angle = static_cast<float>(total % steps_per_turn) * (2 * std::numbers::pi_v<float> / steps_per_turn),
        .srgb = is_srgb(format_) ? 1.0F : 0.0F,
        .time = std::chrono::duration<float>(now - started_).count(),
        .delta = input.delta,
        .pointer_x = input.pointer_x,
        .pointer_y = input.pointer_y};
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
