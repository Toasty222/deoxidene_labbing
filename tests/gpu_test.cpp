#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <string>
#include <string_view>

#include <SDL3/SDL.h>

#include "gpu.hpp"
#include "graphics.hpp"

namespace {
using namespace deoxidene::host;
constexpr std::uint32_t kWidth = 768;
constexpr std::uint32_t kHeight = 512;
constexpr std::uint32_t kPitch = kWidth * 4;
constexpr std::size_t kBytes = static_cast<std::size_t>(kPitch) * kHeight;
static_assert(kPitch % 256 == 0);

// Opt in separately so the pixel test can run without a display server.
auto check_window() -> bool {
    Graphics graphics;
    if (!graphics.initialize()) {
        return false;
    }
    int count{};
    auto windows = adopt<SDL_free>(SDL_GetWindows(&count));
    if (!windows || count != 1) {
        return false;
    }
    auto* window = *windows;
    const auto present = [&graphics] {
        for (int attempt = 0; attempt < 30 && !graphics.poll_close(); ++attempt) {
            switch (graphics.present(attempt)) {
                case Present::shown: return true;
                case Present::failed: return false;
                case Present::skipped: SDL_Delay(16); break;
            }
        }
        return false;
    };
    int before{};
    int after{};
    if (!present() || !SDL_GetWindowSizeInPixels(window, &before, nullptr) ||
        !SDL_SetWindowSize(window, 480, 640) || !SDL_SyncWindow(window) ||
        !SDL_GetWindowSizeInPixels(window, &after, nullptr) || before == after || !present()) {
        std::cerr << "Could not present before and after resize: " << SDL_GetError() << '\n';
        return false;
    }
    SDL_Event escape{};
    escape.type = SDL_EVENT_KEY_DOWN;
    escape.key.key = SDLK_ESCAPE;
    return SDL_PushEvent(&escape) && graphics.poll_close();
}

using Pixels = std::span<const std::uint8_t>;

template <typename Verify>
auto readback(Gpu& gpu, WGPUTexture image, WGPUBuffer buffer, const Verify& verify) -> bool {
    auto encoder = adopt<wgpuCommandEncoderRelease>(wgpuDeviceCreateCommandEncoder(gpu.device(), nullptr));
    auto src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    src.texture = image;
    auto dst = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    dst.buffer = buffer;
    dst.layout.bytesPerRow = kPitch;
    const WGPUExtent3D size{.width = kWidth, .height = kHeight, .depthOrArrayLayers = 1};
    wgpuCommandEncoderCopyTextureToBuffer(encoder.get(), &src, &dst, &size);
    auto commands = adopt<wgpuCommandBufferRelease>(wgpuCommandEncoderFinish(encoder.get(), nullptr));
    const auto command = commands.get();
    wgpuQueueSubmit(gpu.queue(), 1, &command);
    bool mapped = false;
    auto ready = event_callback<WGPUBufferMapCallbackInfo>(&mapped);
    ready.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void* data, void*) {
        *static_cast<bool*>(data) = status == WGPUMapAsyncStatus_Success;
    };
    wgpuBufferMapAsync(buffer, WGPUMapMode_Read, 0, kBytes, ready);
    wgpuDevicePoll(gpu.device(), true, nullptr);
    if (!mapped || !gpu.healthy()) {
        std::cerr << "Could not read the rendered texture\n";
        return false;
    }
    const auto* data = static_cast<const std::uint8_t*>(wgpuBufferGetConstMappedRange(buffer, 0, kBytes));
    const bool ok = data && verify(Pixels{data, kBytes});
    wgpuBufferUnmap(buffer);
    return ok;
}

auto check_triangle(Pixels pixels, bool inverted) -> bool {
    const auto bright = [&](unsigned x, unsigned y) {
        const auto i = y * kPitch + x * 4;
        return pixels[i] + pixels[i + 1] + pixels[i + 2] > 320;
    };
    return !bright(10, 10) && bright(kWidth / 2, kHeight / 2) &&
           bright(kWidth / 2, kHeight / 4) != inverted &&
           bright(kWidth / 2, 3 * kHeight / 4) == inverted;
}

auto capture(Pixels pixels) -> bool {
    std::ofstream output{"triangle.ppm", std::ios::binary};
    output << "P6\n" << kWidth << ' ' << kHeight << "\n255\n";
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
        output.put(static_cast<char>(pixels[i]));
        output.put(static_cast<char>(pixels[i + 1]));
        output.put(static_cast<char>(pixels[i + 2]));
    }
    return output.good();
}

// The fixture lives in CTest's build directory. Never edit the user's shader.
constexpr std::string_view fixture{"reload-fixture.wgsl"};
constexpr std::string_view red = R"(
    struct Scene { size: vec2f, angle: f32, srgb: f32, time: f32 }
    @group(0) @binding(0) var<uniform> scene: Scene;
    @vertex fn vertex_main(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
        let screen = array(vec2f(-1,-1), vec2f(3,-1), vec2f(-1,3));
        return vec4f(screen[i % 3u], 0, 1);
    }
    @fragment fn fragment_main() -> @location(0) vec4f {
        return vec4f(1, 0, 0, 1);
    }
)";

auto save_to(const std::filesystem::path& path, std::string_view source) -> bool {
    std::ofstream file{path, std::ios::binary};
    file << source;
    file.close();
    return file.good();
}

auto save(std::string_view source) -> bool {
    return save_to(fixture, source);
}

constexpr std::string_view compute_fixture{"compute-fixture.wgsl"};
constexpr std::string_view compute_v1 = R"(
    struct Scene { size: vec2f, angle: f32, srgb: f32, time: f32, delta: f32, pointer: vec2f }
    @group(0) @binding(0) var<uniform> scene: Scene;
    @group(0) @binding(1) var<storage, read> prev_particles: array<vec4f>;
    @group(0) @binding(2) var<storage, read_write> particles: array<vec4f>;
    @compute @workgroup_size(64)
    fn compute_main(@builtin(global_invocation_id) id: vec3u) {
        let i = id.x;
        if (i < arrayLength(&particles)) {
            let prev = prev_particles[i];
            particles[i] = vec4f(prev.w + 1.0, scene.delta, scene.pointer.x, prev.w + 1.0);
        }
    }
)";

template <typename Verify>
auto readback_particles(Gpu& gpu, WGPUBuffer staging, const Verify& verify) -> bool {
    auto encoder = adopt<wgpuCommandEncoderRelease>(wgpuDeviceCreateCommandEncoder(gpu.device(), nullptr));
    wgpuCommandEncoderCopyBufferToBuffer(encoder.get(), gpu.particle_buffer(), 0, staging, 0,
                                         Gpu::kParticleBytes);
    auto commands = adopt<wgpuCommandBufferRelease>(wgpuCommandEncoderFinish(encoder.get(), nullptr));
    if (!commands) {
        return false;
    }
    const auto command = commands.get();
    wgpuQueueSubmit(gpu.queue(), 1, &command);
    bool mapped = false;
    bool complete = false;
    struct MapState {
        bool* mapped;
        bool* complete;
    } state{&mapped, &complete};
    auto done = event_callback<WGPUBufferMapCallbackInfo>(&state);
    done.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void* data, void*) {
        auto* out = static_cast<MapState*>(data);
        *out->mapped = status == WGPUMapAsyncStatus_Success;
        *out->complete = true;
    };
    wgpuBufferMapAsync(staging, WGPUMapMode_Read, 0, Gpu::kParticleBytes, done);
    while (!complete) {
        wgpuInstanceProcessEvents(gpu.instance());
    }
    if (!mapped) {
        return false;
    }
    const auto* data = wgpuBufferGetConstMappedRange(staging, 0, Gpu::kParticleBytes);
    bool ok = false;
    if (data) {
        std::array<float, Gpu::kParticleCount * 4> values{};
        std::memcpy(values.data(), data, Gpu::kParticleBytes);
        ok = verify(std::span<const float>{values});
    }
    wgpuBufferUnmap(staging);
    return ok;
}

auto check_compute(Gpu& gpu, WGPUTexture image, WGPUBuffer staging) -> bool {
    using namespace std::chrono_literals;
    auto now = Gpu::Clock::now();
    const auto near = [](float a, float b) { return std::fabs(a - b) < 1e-4F; };
    std::size_t expected_slot = gpu.staging_slot();
    const auto frame = [&](unsigned generation, SceneInput input, float expected_w) {
        now += 200ms;
        expected_slot = (expected_slot + 1) % Gpu::kStagingSlots;
        return gpu.draw(image, 0, now, input) && gpu.healthy() &&
               gpu.staging_slot() == expected_slot && gpu.compute_generation() == generation &&
               readback_particles(gpu, staging, [&](std::span<const float> p) {
                   return near(p[1], input.delta) && near(p[2], input.pointer_x) &&
                          near(p[3], expected_w) && near(p[4 * 63 + 3], expected_w);
               });
    };
    std::string compute_v2{compute_v1};
    compute_v2.replace(compute_v2.find("prev.w + 1.0"), 12, "prev.w + 2.0");
    compute_v2.replace(compute_v2.find("prev.w + 1.0"), 12, "prev.w + 2.0");
    auto incompatible = compute_v2;
    incompatible.replace(incompatible.find("binding(2)"), 10, "binding(3)");
    auto missing_entry = compute_v2;
    missing_entry.replace(missing_entry.find("compute_main"), 12, "other");
    std::error_code error;
    const SceneInput input_a{.delta = 3.0F, .pointer_x = -0.25F, .pointer_y = 0.0F};
    const SceneInput input_b{.delta = 7.0F, .pointer_x = 0.5F, .pointer_y = 0.0F};
    if (!frame(1, input_a, 2.0F) || !frame(1, input_b, 3.0F)) {
        return false;
    }
    // Reset restores both ping-pong buffers back to the initial ring (w == 1.0).
    gpu.reset_particles();
    if (!frame(1, input_a, 2.0F)) {
        return false;
    }
    // Wrap staging ring and exercise live reload, rollback and recovery.
    return save_to(compute_fixture, compute_v2) && frame(2, input_b, 4.0F) &&
           save_to(compute_fixture, "invalid WGSL") && frame(2, input_b, 6.0F) &&
           save_to(compute_fixture, incompatible) && frame(2, input_b, 8.0F) &&
           save_to(compute_fixture, missing_entry) && frame(2, input_b, 10.0F) &&
           save_to(compute_fixture, "") && frame(2, input_b, 12.0F) &&
           std::filesystem::remove(compute_fixture, error) && frame(2, input_b, 14.0F) &&
           save_to(compute_fixture, compute_v1) && frame(3, input_a, 15.0F);
}

auto check_reload(Gpu& gpu, WGPUTexture image, WGPUBuffer buffer) -> bool {
    using namespace std::chrono_literals;
    auto now = Gpu::Clock::now();
    const auto frame = [&](unsigned generation, unsigned channel) {
        now += 200ms;
        return gpu.draw(image, 0, now) && gpu.healthy() && gpu.shader_generation() == generation &&
               readback(gpu, image, buffer, [channel](Pixels pixels) {
                   return pixels[channel] == 255 && pixels[(channel + 1) % 3] == 0 &&
                          pixels[(channel + 2) % 3] == 0;
               });
    };
    std::string green{red};
    green.replace(green.find("1, 0, 0, 1"), 10, "0, step(0.3, scene.time), 0, 1");
    constexpr std::string_view interactive = R"(
        struct Scene { size: vec2f, angle: f32, srgb: f32, time: f32, delta: f32, pointer: vec2f }
        @group(0) @binding(0) var<uniform> scene: Scene;
        @vertex fn vertex_main(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
            let screen = array(vec2f(-1,-1), vec2f(3,-1), vec2f(-1,3));
            return vec4f(screen[i % 3u], 0, 1);
        }
        @fragment fn fragment_main() -> @location(0) vec4f {
            return vec4f(step(4.5, scene.delta), step(0.4, scene.pointer.x), step(scene.pointer.y, -0.4), 1);
        }
    )";
    auto incompatible = green;
    incompatible.replace(incompatible.find("binding(0)"), 10, "binding(1)");
    auto missing_entry = green;
    missing_entry.replace(missing_entry.find("fragment_main"), 13, "other");
    std::error_code error;
    const auto check_interactive = [&] {
        now += 200ms;
        return gpu.draw(image, 0, now, SceneInput{.delta = 5.0F, .pointer_x = 0.5F, .pointer_y = -0.5F}) &&
               gpu.healthy() && gpu.shader_generation() == 4 &&
               readback(gpu, image, buffer, [](Pixels pixels) {
                   return pixels[0] == 255 && pixels[1] == 255 && pixels[2] == 255;
               });
    };
    return frame(1, 0) && save(green) && frame(2, 1) && frame(2, 1) &&
           save("invalid WGSL") && frame(2, 1) && save(incompatible) && frame(2, 1) &&
           save(missing_entry) && frame(2, 1) && save("") && frame(2, 1) &&
           std::filesystem::remove(fixture, error) && frame(2, 1) &&
           save(red) && frame(3, 0) && save(interactive) && check_interactive();
}
}  // namespace

auto main(int argc, char** argv) -> int {
    if (argc == 2 && std::string_view{argv[1]} == "--window") {
        return check_window() ? 0 : 1;
    }
    const bool reload = argc == 2 && std::string_view{argv[1]} == "--reload";
    const bool compute = argc == 2 && std::string_view{argv[1]} == "--compute";
    const bool preview = argc >= 2 && std::string_view{argv[1]} == "--capture";
    std::filesystem::path path;
    std::filesystem::path compute_path;
    if (reload) {
        if (!save(red)) {
            return 1;
        }
        path = fixture;
    } else if (compute) {
        if (!save_to(compute_fixture, compute_v1)) {
            return 1;
        }
        compute_path = compute_fixture;
    } else if (preview && argc == 3) {
        path = argv[2];
    }
    Gpu gpu;
    if (!gpu.initialize(nullptr, path, compute_path)) {
        return 1;
    }
    auto texture = WGPU_TEXTURE_DESCRIPTOR_INIT;
    texture.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc;
    texture.format = gpu.format();
    texture.dimension = WGPUTextureDimension_2D;
    texture.size = {.width = kWidth, .height = kHeight, .depthOrArrayLayers = 1};
    auto image = adopt<wgpuTextureRelease>(wgpuDeviceCreateTexture(gpu.device(), &texture));
    auto staging = WGPU_BUFFER_DESCRIPTOR_INIT;
    staging.size = compute ? Gpu::kParticleBytes : kBytes;
    staging.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
    auto buffer = adopt<wgpuBufferRelease>(wgpuDeviceCreateBuffer(gpu.device(), &staging));
    if (!image || !buffer || !gpu.healthy()) {
        return 1;
    }
    if (compute) {
        if (!check_compute(gpu, image.get(), buffer.get())) {
            std::cerr << "Compute dispatch, reload, rollback or recovery failed\n";
            return 1;
        }
        std::cout << "WebGPU compute buffer readback, reload and rollback verified\n";
        return 0;
    }
    if (reload) {
        if (!check_reload(gpu, image.get(), buffer.get())) {
            std::cerr << "Shader replacement, rollback or recovery failed\n";
            return 1;
        }
        return 0;
    }
    if (preview) {
        return gpu.draw(image.get(), 0) && readback(gpu, image.get(), buffer.get(), capture) ? 0 : 1;
    }
    const auto now = Gpu::Clock::now();
    for (bool inverted : {false, true}) {
        if (!gpu.draw(image.get(), inverted ? 360 : 0, now) ||
            !readback(gpu, image.get(), buffer.get(), [inverted](Pixels pixels) {
                return check_triangle(pixels, inverted);
            })) {
            std::cerr << "WebGPU triangle pixel or rotation check failed\n";
            return 1;
        }
    }
    std::cout << "WebGPU triangle and 180-degree rotation verified by GPU readback\n";
    return 0;
}
