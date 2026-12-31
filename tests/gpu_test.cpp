#include <cstdint>
#include <fstream>
#include <iostream>
#include <span>
#include <string_view>

#include <SDL3/SDL.h>

#include "gpu.hpp"
#include "graphics.hpp"

namespace {
using namespace deoxidene::host;
constexpr std::uint32_t kWidth = 768;
constexpr std::uint32_t kHeight = 512;
constexpr std::uint32_t kPitch = kWidth * 4;
constexpr std::size_t kBytes = kPitch * kHeight;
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

auto check(Gpu& gpu, WGPUTexture image, WGPUBuffer buffer, bool inverted, bool capture) -> bool {
    if (!gpu.draw(image, inverted ? 360 : 0)) {
        return false;
    }
    auto encoder = adopt<wgpuCommandEncoderRelease>(wgpuDeviceCreateCommandEncoder(gpu.device(), nullptr));
    auto src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    src.texture = image;
    auto dst = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    dst.buffer = buffer;
    dst.layout.bytesPerRow = kPitch;
    const WGPUExtent3D size{kWidth, kHeight, 1};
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
    const std::span pixels{data, kBytes};
    const auto bright = [&](unsigned x, unsigned y) {
        const auto i = y * kPitch + x * 4;
        return pixels[i] + pixels[i + 1] + pixels[i + 2] > 320;
    };
    const bool ok = !bright(10, 10) && bright(kWidth / 2, kHeight / 2) &&
                    bright(kWidth / 2, kHeight / 4) != inverted &&
                    bright(kWidth / 2, 3 * kHeight / 4) == inverted;
    if (capture) {
        std::ofstream output{"triangle.ppm", std::ios::binary};
        output << "P6\n" << kWidth << ' ' << kHeight << "\n255\n";
        for (std::size_t i = 0; i < pixels.size(); i += 4) {
            output.put(static_cast<char>(pixels[i]));
            output.put(static_cast<char>(pixels[i + 1]));
            output.put(static_cast<char>(pixels[i + 2]));
        }
    }
    wgpuBufferUnmap(buffer);
    return ok;
}
}  // namespace

auto main(int argc, char** argv) -> int {
    if (argc == 2 && std::string_view{argv[1]} == "--window") {
        return check_window() ? 0 : 1;
    }
    Gpu gpu;
    if (!gpu.initialize(nullptr)) {
        return 1;
    }
    auto texture = WGPU_TEXTURE_DESCRIPTOR_INIT;
    texture.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc;
    texture.format = gpu.format();
    texture.dimension = WGPUTextureDimension_2D;
    texture.size = {kWidth, kHeight, 1};
    auto image = adopt<wgpuTextureRelease>(wgpuDeviceCreateTexture(gpu.device(), &texture));
    auto staging = WGPU_BUFFER_DESCRIPTOR_INIT;
    staging.size = kBytes;
    staging.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
    auto buffer = adopt<wgpuBufferRelease>(wgpuDeviceCreateBuffer(gpu.device(), &staging));
    const bool capture = argc == 2 && std::string_view{argv[1]} == "--capture";
    if (!image || !buffer || !gpu.healthy() ||
        !check(gpu, image.get(), buffer.get(), false, capture) ||
        !check(gpu, image.get(), buffer.get(), true, false)) {
        std::cerr << "WebGPU triangle pixel or rotation check failed\n";
        return 1;
    }
    std::cout << "WebGPU triangle and 180-degree rotation verified by GPU readback\n";
    return 0;
}
