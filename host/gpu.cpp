#include "gpu.hpp"

#include <algorithm>
#include <array>
#include <cmath>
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

constexpr std::size_t kUniformBytes = 64;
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
    float look{};
    float petals{};
    float twist{};
    float speed{};
    float hue{};
    float orbit_radius{};
    float orbit_speed{};
    float follow{};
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

auto compile_shader(WGPUDevice device, WGPUInstance instance, const std::string& source)
    -> Handle<WGPUShaderModule, wgpuShaderModuleRelease> {
    const char* cursor = source.data();
    auto remaining = source.size();
    while (remaining != 0) {
        const auto codepoint = SDL_StepUTF8(&cursor, &remaining);
        if (codepoint == 0 || codepoint == SDL_INVALID_UNICODE_CODEPOINT) {
            std::cerr << "Expected WGSL text encoded as UTF-8\n";
            return {};
        }
    }
    auto wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = {.data = source.data(), .length = source.size()};
    auto shader_desc = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    shader_desc.nextInChain = &wgsl.chain;
    wgpuDevicePushErrorScope(device, WGPUErrorFilter_Validation);
    auto shader = adopt<wgpuShaderModuleRelease>(wgpuDeviceCreateShaderModule(device, &shader_desc));
    if (!validation_passed(device, instance) || !shader) {
        return {};
    }
    return shader;
}

auto is_srgb(WGPUTextureFormat format) -> bool {
    return format == WGPUTextureFormat_BGRA8UnormSrgb || format == WGPUTextureFormat_RGBA8UnormSrgb;
}

}  // namespace

auto Gpu::initialize(WGPUSurface surface, std::filesystem::path shader, std::filesystem::path compute) -> bool {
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
    reset_particles();
    shader_path_ = shader.empty() ? std::filesystem::path{DEOX_SHADER} : std::move(shader);
    compute_path_ = compute.empty() ? std::filesystem::path{DEOX_COMPUTE_SHADER} : std::move(compute);
    std::cout << "Watching " << shader_path_ << " and " << compute_path_ << '\n';
    started_ = Clock::now();
    poll_shaders(started_);
    return pipeline_ && compute_pipeline_ && healthy();
}

void Gpu::poll_shaders(Clock::time_point now) {
    if (now < next_check_) {
        return;
    }
    next_check_ = now + kPollInterval;
    // Compare contents so atomic saves and rapid edits with the same timestamp work.
    auto source = read_shader(shader_path_);
    if (source != last_attempt_ || !pipeline_) {
        last_attempt_ = std::move(source);
        if (!last_attempt_) {
            std::cerr << "Cannot read shader (missing, empty or over 1 MiB): " << shader_path_ << '\n';
        } else if (replace_pipeline(*last_attempt_)) {
            ++generation_;
            std::cout << "Activated " << shader_path_.filename().string() << " generation " << generation_
                      << '\n'
                      << std::flush;
        } else if (pipeline_) {
            std::cerr << "Keeping shader generation " << generation_ << ". Save a valid edit to retry.\n";
        }
    }
    auto compute_source = read_shader(compute_path_);
    if (compute_source != last_compute_attempt_ || !compute_pipeline_) {
        last_compute_attempt_ = std::move(compute_source);
        if (!last_compute_attempt_) {
            std::cerr << "Cannot read compute shader (missing, empty or over 1 MiB): " << compute_path_ << '\n';
        } else if (replace_compute_pipeline(*last_compute_attempt_)) {
            ++compute_generation_;
            std::cout << "Activated " << compute_path_.filename().string() << " generation "
                      << compute_generation_ << '\n'
                      << std::flush;
        } else if (compute_pipeline_) {
            std::cerr << "Keeping compute shader generation " << compute_generation_
                      << ". Save a valid edit to retry.\n";
        }
    }
}

auto Gpu::replace_pipeline(const std::string& source) -> bool {
    auto shader = compile_shader(device(), instance(), source);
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

auto Gpu::replace_compute_pipeline(const std::string& source) -> bool {
    auto shader = compile_shader(device(), instance(), source);
    if (!shader || !healthy()) {
        return false;
    }
    auto pipeline = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
    pipeline.layout = compute_layout_.get();
    pipeline.compute.module = shader.get();
    pipeline.compute.entryPoint = {.data = "compute_main", .length = WGPU_STRLEN};
    wgpuDevicePushErrorScope(device(), WGPUErrorFilter_Validation);
    auto candidate = adopt<wgpuComputePipelineRelease>(wgpuDeviceCreateComputePipeline(device(), &pipeline));
    if (!validation_passed(device(), instance()) || !candidate || !healthy()) {
        return false;
    }
    compute_pipeline_ = std::move(candidate);
    return true;
}

void Gpu::reset_particles() {
    if (!queue_ || !storage_.at(0) || !storage_.at(1)) {
        return;
    }
    constexpr float kInitialRadius = 0.62F;
    constexpr std::size_t kFloatsPerParticle = 4;
    std::array<float, kParticleCount * kFloatsPerParticle> initial{};
    for (std::uint32_t i = 0; i < kParticleCount; ++i) {
        const float frac = static_cast<float>(i) / static_cast<float>(kParticleCount);
        const float theta = frac * 2.0F * std::numbers::pi_v<float>;
        const auto base = static_cast<std::size_t>(i) * kFloatsPerParticle;
        initial.at(base) = std::cos(theta) * kInitialRadius;
        initial.at(base + 1) = std::sin(theta) * kInitialRadius;
        initial.at(base + 2) = frac;
        initial.at(base + 3) = 1.0F;
    }
    wgpuQueueWriteBuffer(queue(), storage_.at(0).get(), 0, initial.data(), kParticleBytes);
    wgpuQueueWriteBuffer(queue(), storage_.at(1).get(), 0, initial.data(), kParticleBytes);
    ping_pong_ = 0;
    last_output_ = 1;
}

auto Gpu::prepare_bindings() -> bool {
    // Keep both contracts fixed: triple-buffered uniform staging + ping-pong storage buffers.
    auto uniform_desc = WGPU_BUFFER_DESCRIPTOR_INIT;
    uniform_desc.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
    uniform_desc.size = sizeof(Uniforms);
    uniform_.reset(wgpuDeviceCreateBuffer(device(), &uniform_desc));
    auto staging_desc = WGPU_BUFFER_DESCRIPTOR_INIT;
    staging_desc.usage = WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst;
    staging_desc.size = sizeof(Uniforms);
    for (auto& slot : staging_) {
        slot.reset(wgpuDeviceCreateBuffer(device(), &staging_desc));
        if (!slot) {
            return false;
        }
    }
    auto storage_desc = WGPU_BUFFER_DESCRIPTOR_INIT;
    storage_desc.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst;
    storage_desc.size = kParticleBytes;
    for (auto& buffer : storage_) {
        buffer.reset(wgpuDeviceCreateBuffer(device(), &storage_desc));
        if (!buffer) {
            return false;
        }
    }
    if (!uniform_ || !healthy()) {
        return false;
    }

    struct BindingSpec {
        std::uint32_t slot;
        WGPUShaderStage visibility;
        WGPUBufferBindingType type;
        std::uint64_t size;
    };
    auto make_binding = [](const BindingSpec& spec) {
        auto entry = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        entry.binding = spec.slot;
        entry.visibility = spec.visibility;
        entry.buffer.type = spec.type;
        entry.buffer.minBindingSize = spec.size;
        return entry;
    };
    auto make_entry = [](std::uint32_t slot, WGPUBuffer resource, std::uint64_t size) {
        auto entry = WGPU_BIND_GROUP_ENTRY_INIT;
        entry.binding = slot;
        entry.buffer = resource;
        entry.size = size;
        return entry;
    };

    const std::array render_layout_entries{
        make_binding({.slot = 0,
                      .visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment,
                      .type = WGPUBufferBindingType_Uniform,
                      .size = sizeof(Uniforms)}),
        make_binding({.slot = 1,
                      .visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment,
                      .type = WGPUBufferBindingType_ReadOnlyStorage,
                      .size = kParticleBytes})};
    auto render_bindings = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    render_bindings.entryCount = render_layout_entries.size();
    render_bindings.entries = render_layout_entries.data();
    auto render_bgl = adopt<wgpuBindGroupLayoutRelease>(wgpuDeviceCreateBindGroupLayout(device(), &render_bindings));
    if (!render_bgl || !healthy()) {
        return false;
    }
    const auto render_bgl_handle = render_bgl.get();
    auto render_pl = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    render_pl.bindGroupLayoutCount = 1;
    render_pl.bindGroupLayouts = &render_bgl_handle;
    layout_.reset(wgpuDeviceCreatePipelineLayout(device(), &render_pl));

    const std::array compute_layout_entries{
        make_binding({.slot = 0,
                      .visibility = WGPUShaderStage_Compute,
                      .type = WGPUBufferBindingType_Uniform,
                      .size = sizeof(Uniforms)}),
        make_binding({.slot = 1,
                      .visibility = WGPUShaderStage_Compute,
                      .type = WGPUBufferBindingType_ReadOnlyStorage,
                      .size = kParticleBytes}),
        make_binding({.slot = 2,
                      .visibility = WGPUShaderStage_Compute,
                      .type = WGPUBufferBindingType_Storage,
                      .size = kParticleBytes})};
    auto compute_bindings = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    compute_bindings.entryCount = compute_layout_entries.size();
    compute_bindings.entries = compute_layout_entries.data();
    auto compute_bgl = adopt<wgpuBindGroupLayoutRelease>(wgpuDeviceCreateBindGroupLayout(device(), &compute_bindings));
    if (!compute_bgl || !healthy()) {
        return false;
    }
    const auto compute_bgl_handle = compute_bgl.get();
    auto compute_pl = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    compute_pl.bindGroupLayoutCount = 1;
    compute_pl.bindGroupLayouts = &compute_bgl_handle;
    compute_layout_.reset(wgpuDeviceCreatePipelineLayout(device(), &compute_pl));

    for (std::size_t slot = 0; slot < 2; ++slot) {
        const std::size_t next = 1 - slot;
        const std::array render_entries{make_entry(0, uniform_.get(), sizeof(Uniforms)),
                                          make_entry(1, storage_.at(next).get(), kParticleBytes)};
        auto render_group = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        render_group.layout = render_bgl.get();
        render_group.entryCount = render_entries.size();
        render_group.entries = render_entries.data();
        group_.at(slot).reset(wgpuDeviceCreateBindGroup(device(), &render_group));

        const std::array compute_entries{make_entry(0, uniform_.get(), sizeof(Uniforms)),
                                           make_entry(1, storage_.at(slot).get(), kParticleBytes),
                                           make_entry(2, storage_.at(next).get(), kParticleBytes)};
        auto compute_group = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        compute_group.layout = compute_bgl.get();
        compute_group.entryCount = compute_entries.size();
        compute_group.entries = compute_entries.data();
        compute_group_.at(slot).reset(wgpuDeviceCreateBindGroup(device(), &compute_group));
    }

    return layout_ && compute_layout_ && group_.at(0) && group_.at(1) && compute_group_.at(0) &&
           compute_group_.at(1) && healthy();
}

auto Gpu::draw(WGPUTexture target, std::int64_t total, Clock::time_point now, SceneInput input) -> bool {
    poll_shaders(now);
    if (!pipeline_ || !compute_pipeline_ || !healthy()) {
        return false;
    }
    const std::uint32_t target_width = wgpuTextureGetWidth(target);
    const std::uint32_t target_height = wgpuTextureGetHeight(target);
    const std::uint32_t view_width =
        input.viewport_width > 0 && input.viewport_width <= target_width ? input.viewport_width : target_width;
    constexpr int steps_per_turn = 720;
    const Uniforms uniforms{
        .width = static_cast<float>(view_width),
        .height = static_cast<float>(target_height),
        .angle = static_cast<float>(total % steps_per_turn) * (2 * std::numbers::pi_v<float> / steps_per_turn),
        .srgb = is_srgb(format_) ? 1.0F : 0.0F,
        .time = std::chrono::duration<float>(now - started_).count(),
        .delta = input.delta,
        .pointer_x = input.pointer_x,
        .pointer_y = input.pointer_y,
        .look = input.params.look,
        .petals = input.params.petals,
        .twist = input.params.twist,
        .speed = input.params.speed,
        .hue = input.params.hue,
        .orbit_radius = input.params.orbit_radius,
        .orbit_speed = input.params.orbit_speed,
        .follow = input.params.follow};
    auto* staging = staging_.at(staging_slot_).get();
    staging_slot_ = (staging_slot_ + 1) % kStagingSlots;
    wgpuQueueWriteBuffer(queue(), staging, 0, &uniforms, sizeof(uniforms));

    const std::size_t slot = ping_pong_;
    last_output_ = 1 - slot;
    ping_pong_ = last_output_;

    auto view = adopt<wgpuTextureViewRelease>(wgpuTextureCreateView(target, nullptr));
    auto encoder = adopt<wgpuCommandEncoderRelease>(wgpuDeviceCreateCommandEncoder(device(), nullptr));
    if (!view || !encoder || !healthy()) {
        return false;
    }
    wgpuCommandEncoderCopyBufferToBuffer(encoder.get(), staging, 0, uniform_.get(), 0, sizeof(uniforms));

    auto compute_pass_desc = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
    auto compute_pass =
        adopt<wgpuComputePassEncoderRelease>(wgpuCommandEncoderBeginComputePass(encoder.get(), &compute_pass_desc));
    if (!compute_pass) {
        return false;
    }
    wgpuComputePassEncoderSetPipeline(compute_pass.get(), compute_pipeline_.get());
    wgpuComputePassEncoderSetBindGroup(compute_pass.get(), 0, compute_group_.at(slot).get(), 0, nullptr);
    wgpuComputePassEncoderDispatchWorkgroups(compute_pass.get(), 1, 1, 1);
    wgpuComputePassEncoderEnd(compute_pass.get());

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
    wgpuRenderPassEncoderSetViewport(pass.get(), 0.0F, 0.0F, static_cast<float>(view_width),
                                     static_cast<float>(target_height), 0.0F, 1.0F);
    wgpuRenderPassEncoderSetScissorRect(pass.get(), 0, 0, view_width, target_height);
    wgpuRenderPassEncoderSetBindGroup(pass.get(), 0, group_.at(slot).get(), 0, nullptr);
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
